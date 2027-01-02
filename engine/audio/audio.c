/* Game-thread side: lifecycle, resident cache, voice allocation, descriptors, music, volumes. */
#include "audio/audio_internal.h"
#include "audio/soundscape.h"
#include "audio/device.h"
#include "core/log.h"
#include "core/profile.h"

#include <math.h>
#include <string.h>

OskAudio *osk_audio_state;
static f32 s_cat_duck[OSK_SCAT_COUNT];
static f32 s_underwater;

static int mixer_thread(void *arg)
{
    OskAudio *a = arg;
    u32 grain = a->cfg.grain, which = 0;
    int open = 0;
    while (!atomic_load(&a->quit)) {
        if (!open) {
            if (osk_audio_device_open(grain) < 0) {
                atomic_fetch_add(&a->device_errors, 1);
                osk_thread_sleep_us(100000);
                continue;
            }
            open = 1;
        }
        osk_audio_render(a->out[which], grain);
        if (osk_audio_device_write(a->out[which]) < 0) {
            /* e.g. after suspend/resume: reopen, never spin */
            atomic_fetch_add(&a->device_errors, 1);
            osk_audio_device_close();
            open = 0;
            osk_thread_sleep_us(50000);
        }
        which ^= 1;
    }
    if (open)
        osk_audio_device_close();
    return 0;
}

OskResult osk_audio_init(const OskAudioConfig *cfg)
{
    if (osk_audio_state)
        return OSK_ERR_BUSY;
    OskAudioConfig c = { 0 };
    if (cfg)
        c = *cfg;
    else
        c.threaded = 1;
    if (!c.grain)
        c.grain = 512;
    if (!c.memory_bytes)
        c.memory_bytes = 6u * 1024 * 1024;
    if (!c.streams)
        c.streams = 6;
    if (!c.stream_chunk_bytes)
        c.stream_chunk_bytes = 16u * 1024;
    if (!c.stream_chunks)
        c.stream_chunks = 4;
    if (!c.stream_threshold)
        c.stream_threshold = 192u * 1024;
    if ((c.grain & 63) || c.grain > OSK_AUDIO_MAX_GRAIN || c.streams > OSK_AUDIO_MAX_STREAMS ||
        c.stream_chunks < 2 || c.stream_chunks > OSK_STREAM_MAX_CHUNKS ||
        c.stream_chunk_bytes < OSK_SOUND_MAX_CHANNELS * OSK_SOUND_BLOCK_BYTES) {
        OSK_LOGE("audio: bad configuration");
        return OSK_ERR_GENERIC;
    }

    OskVmemBlock block;
    OskResult r = osk_vmem_alloc_tagged(OSK_VMEM_MAIN_CACHED, c.memory_bytes, OSK_MEM_AUDIO, &block);
    if (r != OSK_OK) {
        OSK_LOGE("audio: cannot allocate %u bytes", (unsigned)c.memory_bytes);
        return r;
    }
    OskHeap *heap = osk_heap_create(block.base, block.size);
    OskAudio *a = heap ? osk_heap_alloc(heap, sizeof *a, 64) : NULL;
    if (!a) {
        osk_vmem_free(&block);
        return OSK_ERR_NOMEM;
    }
    memset(a, 0, sizeof *a);
    a->cfg = c;
    a->block = block;
    a->heap = heap;
    int ok = 1;
    for (u32 i = 0; i < c.streams; i++) {
        a->streams[i].buf = osk_heap_alloc(heap, (size_t)c.stream_chunk_bytes * c.stream_chunks, 64);
        ok &= a->streams[i].buf != NULL;
    }
    for (int i = 0; i < 2; i++) {
        a->out[i] = osk_heap_alloc(heap, (size_t)c.grain * 4, 64);
        ok &= a->out[i] != NULL;
    }
    if (!ok) {
        OSK_LOGE("audio: budget too small for %u streams", (unsigned)c.streams);
        osk_vmem_free(&block);
        return OSK_ERR_NOMEM;
    }
    a->master = 1.0f;
    for (int i = 0; i < OSK_SCAT_COUNT; i++) {
        a->category_volume[i] = 1.0f;
        s_cat_duck[i] = 1.0f;
    }
    for (u32 i = 0; i < OSK_AUDIO_MAX_SNCT; i++)
        a->snct_duck[i] = 1.0f;
    a->doppler_scale = 1.0f;
    a->reverb_transition_sec = 2.0f;            /* fReverbTransitionTime:Audio */
    a->speech_atten_linear = powf(10.0f, -6.0f / 20.0f); /* fNonHighlightSpeechAtten:Audio (-6 dB) */
    a->speech_overlap_sec = 0.5f;               /* fHighlightSpeechOverlap:Audio */
    a->last_update_us = osk_time_us();
    s_underwater = 0.0f;
    a->listener.forward[1] = 1.0f;
    a->listener.up[2] = 1.0f;
    a->rng = 0x9e3779b9u;
    osk_sem_init(&a->io_wake, 0);
    osk_audio_state = a;

    if (c.threaded) {
        a->io_thread = osk_thread_create("osk_audio_io", osk_audio_io_thread, a, OSK_PRIO_LOW, OSK_CORE_ANY, 0);
        a->mix_thread = osk_thread_create("osk_audio_mix", mixer_thread, a, OSK_PRIO_HIGH, OSK_CORE_2, 0);
        if (!a->io_thread || !a->mix_thread) {
            osk_audio_shutdown();
            return OSK_ERR_GENERIC;
        }
    }
    return OSK_OK;
}

void osk_audio_shutdown(void)
{
    OskAudio *a = osk_audio_state;
    if (!a)
        return;
    osk_soundscape_shutdown();
    atomic_store(&a->quit, 1);
    osk_sem_signal(&a->io_wake, 4);
    if (a->mix_thread)
        osk_thread_join(a->mix_thread);
    if (a->io_thread)
        osk_thread_join(a->io_thread);
    for (u32 i = 0; i < a->pak_count; i++)
        osk_file_close(&a->paks[i].file);
    osk_sem_destroy(&a->io_wake);
    OskVmemBlock block = a->block;
    osk_audio_state = NULL;
    for (int i = 0; i < OSK_SCAT_COUNT; i++)
        s_cat_duck[i] = 1.0f;
    s_underwater = 0.0f;
    osk_vmem_free(&block);
}

static int push(OskAudio *a, const OskCmd *c)
{
    u32 head = atomic_load_explicit(&a->qhead, memory_order_relaxed);
    if (head - atomic_load_explicit(&a->qtail, memory_order_acquire) >= OSK_AUDIO_QUEUE) {
        atomic_fetch_add(&a->dropped, 1);
        return 0;
    }
    a->queue[head % OSK_AUDIO_QUEUE] = *c;
    atomic_store_explicit(&a->qhead, head + 1, memory_order_release);
    return 1;
}

/* ---- resident cache ---- */

static int evict_one(OskAudio *a)
{
    OskCacheEntry *victim = NULL;
    for (u32 i = 0; i < OSK_AUDIO_CACHE_SLOTS; i++) {
        OskCacheEntry *c = &a->cache[i];
        int s = atomic_load_explicit(&c->state, memory_order_acquire);
        if ((s != CACHE_READY && s != CACHE_FAILED) || atomic_load_explicit(&c->refs, memory_order_acquire))
            continue;
        if (!victim || c->stamp < victim->stamp)
            victim = c;
    }
    if (!victim)
        return 0;
    osk_heap_free(a->heap, victim->data);
    victim->data = NULL;
    victim->key = 0;
    atomic_store(&victim->state, CACHE_FREE);
    return 1;
}

static int cache_get(OskAudio *a, u64 key, const OskAudioEntry *e, OskAudioPak *pak)
{
    int free_slot = -1;
    for (u32 i = 0; i < OSK_AUDIO_CACHE_SLOTS; i++) {
        OskCacheEntry *c = &a->cache[i];
        int s = atomic_load_explicit(&c->state, memory_order_acquire);
        if (s == CACHE_FREE) {
            if (free_slot < 0)
                free_slot = (int)i;
        } else if (c->key == key && s != CACHE_FAILED) {
            c->stamp = ++a->stamp;
            return (int)i;
        }
    }
    if (free_slot < 0) {
        if (!evict_one(a))
            return -1;
        return cache_get(a, key, e, pak);
    }
    u8 *data;
    while (!(data = osk_heap_alloc(a->heap, e->size, 16))) {
        if (!evict_one(a)) {
            OSK_LOGW("audio: no memory for a %u byte sound", (unsigned)e->size);
            return -1;
        }
    }
    OskCacheEntry *c = &a->cache[free_slot];
    c->key = key;
    c->data = data;
    c->size = e->size;
    c->pak = pak;
    c->offset = osk_audio_entry_offset(e);
    c->stamp = ++a->stamp;
    atomic_store(&c->refs, 0);
    atomic_store_explicit(&c->state, CACHE_LOADING, memory_order_release);
    osk_sem_signal(&a->io_wake, 1);
    return free_slot;
}

OskResult osk_audio_prefetch(u64 key)
{
    OskAudio *a = osk_audio_state;
    OskAudioPak *pak;
    const OskAudioEntry *e = a ? osk_audio_pak_find(key, &pak) : NULL;
    if (!e)
        return OSK_ERR_NOT_FOUND;
    if (e->size > a->cfg.stream_threshold)
        return OSK_OK; /* streamed at play time */
    return cache_get(a, key, e, pak) < 0 ? OSK_ERR_NOMEM : OSK_OK;
}

/* ---- voices ---- */

static int slot_busy(OskAudio *a, u32 i)
{
    return a->game[i].gen && atomic_load_explicit(&a->done_gen[i], memory_order_acquire) != a->game[i].gen;
}

static OskGameVoice *lookup(OskVoice h, u32 *slot)
{
    OskAudio *a = osk_audio_state;
    u32 i = h & 0xff;
    if (!a || !h || i >= OSK_AUDIO_VOICES || a->game[i].gen != (h >> 8) || !slot_busy(a, i))
        return NULL;
    *slot = i;
    return &a->game[i];
}

static int find_snct_index(const OskAudio *a, u32 form_id)
{
    if (!a || !a->snct || !a->snct_count || !form_id)
        return -1;
    u32 lo = 0, hi = a->snct_count;
    while (lo < hi) {
        u32 mid = lo + (hi - lo) / 2;
        if (a->snct[mid].form_id < form_id)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo < a->snct_count && a->snct[lo].form_id == form_id ? (int)lo : -1;
}

static int snct_mutes_submerged(const OskAudio *a, u32 form_id)
{
    for (int depth = 0; form_id && depth < 12; depth++) {
        int idx = find_snct_index(a, form_id);
        if (idx < 0)
            break;
        if (a->snct[idx].flags & OSK_SSC_SNCTF_MUTE_SUBMERGED)
            return 1;
        form_id = a->snct[idx].parent_form_id;
    }
    return 0;
}

f32 osk_audio_snct_effective_volume(u32 snct_form_id)
{
    OskAudio *a = osk_audio_state;
    if (!a || !a->snct || !snct_form_id)
        return 1.0f;
    f32 vol = 1.0f;
    u32 cur = snct_form_id;
    for (int depth = 0; cur && depth < 12; depth++) {
        int idx = find_snct_index(a, cur);
        if (idx < 0)
            break;
        vol *= (f32)a->snct[idx].static_vol_u16 * (1.0f / 65535.0f);
        if ((u32)idx < OSK_AUDIO_MAX_SNCT)
            vol *= a->snct_duck[idx];
        cur = a->snct[idx].parent_form_id;
    }
    return vol;
}

/* Final volume, pan and occlusion low-pass of a voice from its settings and the listener. */
static void voice_mix(OskAudio *a, OskGameVoice *g, u32 slot, f32 *volume, f32 *pan, f32 *lpf)
{
    f32 v = g->volume * a->master * a->category_volume[g->category] * s_cat_duck[g->category];
    if (g->snct_form_id && a->snct)
        v *= osk_audio_snct_effective_volume(g->snct_form_id);
    /* Speech highlight / overlap attenuation (fNonHighlightSpeechAtten / fHighlightSpeechOverlap). */
    if (g->category == OSK_SCAT_VOICE && a->highlight_voice) {
        const OskVoice this_h = (g->gen << 8) | slot;
        const int hl_active = osk_audio_is_playing(a->highlight_voice) || a->speech_overlap_rem > 0.0f;
        if (hl_active && this_h != a->highlight_voice)
            v *= a->speech_atten_linear;
    }
    *pan = g->pan;
    *lpf = 1.0f;
    if (g->positional) {
        f32 att;
        osk_audio_spatialize(&a->listener, g->pos, &g->atten, &att, pan);
        v *= att;
        if (att > 0.0f && a->occ_fn && (!g->occ_at || a->updates - g->occ_at >= 8u + (slot & 3u))) {
            /* A ray through the whole scene for every sound that is heard: some six times a second is enough for each. */
            g->occ = a->occ_fn(a->occ_user, a->listener.pos, g->pos);
            g->occ_at = a->updates | !a->updates;
        }
        if (v > 0.0f) {
            f32 occ = a->occ_fn ? g->occ : 0.0f;
            f32 pocc = osk_audio_eval_portal_occlusion(a->listener.pos, g->pos);
            if (pocc > occ)
                occ = pocc;
            if (occ > 0.0f) {
                v *= osk_audio_occlusion_gain(occ);
                *lpf = osk_audio_occlusion_lpf(occ);
            }
        }
    }
    if (s_underwater > 0.001f && g->category != OSK_SCAT_UI && g->category != OSK_SCAT_MUSIC) {
        if (g->snct_form_id && snct_mutes_submerged(a, g->snct_form_id))
            v *= (1.0f - s_underwater);
        else
            v *= (1.0f - 0.35f * s_underwater);
        f32 uw_lpf = 1.0f - 0.85f * s_underwater;
        if (uw_lpf < *lpf)
            *lpf = uw_lpf;
    }
    /* A NaN never compares as a change, so one bad position would leave the voice silent for good. */
    if (!(v >= 0.0f))
        v = 0.0f;
    if (*pan != *pan)
        *pan = 0.0f;
    if (*lpf != *lpf)
        *lpf = 1.0f;
    *volume = v;
}

static f32 effective_pitch(const OskAudio *a, const OskGameVoice *g)
{
    f32 p = g->pitch;
    if (g->positional && a->doppler_scale > 0.0f) {
        const int moving = (g->vel[0] != 0.0f || g->vel[1] != 0.0f || g->vel[2] != 0.0f ||
                            a->listener_vel[0] != 0.0f || a->listener_vel[1] != 0.0f || a->listener_vel[2] != 0.0f);
        if (moving)
            p *= osk_audio_doppler_pitch(a->listener.pos, a->listener_vel, g->pos, g->vel, a->doppler_scale);
    }
    return p == p ? p : 1.0f;
}

static void send_gain(OskAudio *a, u32 slot)
{
    OskGameVoice *g = &a->game[slot];
    f32 v, pan, lpf;
    voice_mix(a, g, slot, &v, &pan, &lpf);
    if (fabsf(v - g->sent_volume) >= 1.0f / 512.0f || fabsf(pan - g->sent_pan) >= 1.0f / 128.0f ||
        fabsf(lpf - g->sent_lpf) >= 1.0f / 64.0f || (v == 0.0f && g->sent_volume != 0.0f)) {
        OskCmd c = { .type = CMD_GAIN, .slot = (u8)slot, .gen = g->gen, .cache = -1, .stream = -1, .a = v, .b = pan, .c = lpf };
        if (push(a, &c)) {
            g->sent_volume = v;
            g->sent_pan = pan;
            g->sent_lpf = lpf;
        }
    }
    f32 ep = effective_pitch(a, g);
    if (fabsf(ep - g->sent_pitch) >= 1.0f / 256.0f) {
        OskCmd cp = { .type = CMD_PITCH, .slot = (u8)slot, .gen = g->gen, .cache = -1, .stream = -1, .a = ep };
        if (push(a, &cp))
            g->sent_pitch = ep;
    }
}

void osk_audio_default_params(OskPlayParams *p)
{
    memset(p, 0, sizeof *p);
    p->volume = 1.0f;
    p->pitch = 1.0f;
    p->priority = 128;
    p->loop = -1;
    osk_audio_default_attenuation(&p->atten);
}

static int pick_slot(OskAudio *a, u8 priority)
{
    int victim = -1;
    f32 victim_score = 0.0f;
    for (u32 i = 0; i < OSK_AUDIO_VOICES; i++) {
        if (!slot_busy(a, i))
            return (int)i;
        const OskGameVoice *g = &a->game[i];
        if (!g->stopping && (g->category == OSK_SCAT_MUSIC || g->priority > priority))
            continue;
        f32 score = (f32)g->priority * 2.0f + g->sent_volume; /* priority first, then loudness */
        if (victim < 0 || score < victim_score) {
            victim = (int)i;
            victim_score = score;
        }
    }
    return victim;
}

OskVoice osk_audio_play(u64 key, const OskPlayParams *params)
{
    OskAudio *a = osk_audio_state;
    if (!a)
        return 0;
    OskPlayParams p;
    if (params)
        p = *params;
    else
        osk_audio_default_params(&p);
    if (p.category >= OSK_SCAT_COUNT)
        p.category = OSK_SCAT_SFX;
    if (!(p.loop_start_sec >= 0.0f) || !(p.loop_end_sec > p.loop_start_sec) || p.loop_end_sec > 3600.0f)
        p.loop_start_sec = p.loop_end_sec = 0.0f; /* no usable cue points */
    OskAudioPak *pak;
    const OskAudioEntry *e = osk_audio_pak_find(key, &pak);
    if (!e)
        return 0;

    OskGameVoice g = { 0 };
    g.category = p.category;
    g.priority = p.priority;
    g.positional = p.positional;
    g.snct_form_id = p.snct_form_id;
    g.reverb_send_pct = p.reverb_send_enc > 0
                            ? (u8)(p.reverb_send_enc > 101 ? 100 : p.reverb_send_enc - 1)
                            : (u8)((p.category == OSK_SCAT_MUSIC || p.category == OSK_SCAT_UI) ? 0 : OSK_AUDIO_DEFAULT_SEND);
    g.volume = p.volume;
    g.pan = p.pan;
    g.pitch = p.pitch;
    memcpy(g.pos, p.pos, sizeof g.pos);
    g.atten = p.atten;
    f32 volume, pan, lpf;
    voice_mix(a, &g, 0xFFu, &volume, &pan, &lpf);
    /* out of earshot: distance and the sound's own level only. The player's volume settings (mute.txt, a category
     * at 0) must not change what plays: voices time scene lines and lip sync, silent or not. */
    f32 heard = g.volume;
    if (p.positional) {
        f32 att, hp;
        osk_audio_spatialize(&a->listener, g.pos, &g.atten, &att, &hp);
        heard *= att;
    }
    if (p.positional && p.loop == 0 && heard <= 0.0f) {
        atomic_fetch_add(&a->rejected, 1);
        return 0;
    }

    /* Check the queue first (2 slots when occluded LPF follows START) so no cache reference or stream slot can leak. */
    const u32 need_slots = (lpf < 0.999f) ? 2u : 1u;
    if (atomic_load(&a->qhead) - atomic_load(&a->qtail) + need_slots > OSK_AUDIO_QUEUE) {
        atomic_fetch_add(&a->dropped, 1);
        return 0;
    }
    int stream = p.stream || p.category == OSK_SCAT_MUSIC || e->size > a->cfg.stream_threshold;
    int stream_slot = -1, cache_slot = -1;
    if (stream) {
        for (u32 i = 0; i < a->cfg.streams && stream_slot < 0; i++)
            if (atomic_load_explicit(&a->streams[i].state, memory_order_acquire) == STREAM_FREE)
                stream_slot = (int)i;
        if (stream_slot < 0) {
            /* Every stream is taken (music crossfade, beds): a sound of moderate size, such as a long voice
             * line, plays from memory rather than not at all. */
            if (p.category == OSK_SCAT_MUSIC || e->size / 4u > a->cfg.stream_threshold) {
                atomic_fetch_add(&a->rejected, 1);
                return 0;
            }
            stream = 0;
        }
    }
    int slot = pick_slot(a, p.priority);
    if (slot < 0) {
        atomic_fetch_add(&a->rejected, 1);
        return 0;
    }
    if (stream) {
        OskStream *s = &a->streams[stream_slot];
        s->pak = pak;
        s->offset = osk_audio_entry_offset(e);
        s->size = e->size;
        s->loop_override = p.loop;
        s->loop_start_sec = p.loop_start_sec;
        s->loop_end_sec = p.loop_end_sec;
        s->loop_count = p.loop_count;
        atomic_store(&s->released, 0);
        atomic_store_explicit(&s->state, STREAM_REQUESTED, memory_order_release);
        osk_sem_signal(&a->io_wake, 1);
    } else {
        cache_slot = cache_get(a, key, e, pak);
        if (cache_slot < 0) {
            atomic_fetch_add(&a->rejected, 1);
            return 0;
        }
        atomic_fetch_add(&a->cache[cache_slot].refs, 1);
    }

    if (slot_busy(a, (u32)slot))
        atomic_fetch_add(&a->stolen, 1);
    u32 gen = (a->game[slot].gen + 1) & 0xffffff;
    g.gen = gen ? gen : 1;
    g.sent_volume = volume;
    g.sent_pan = pan;
    g.sent_lpf = lpf;
    g.sent_pitch = effective_pitch(a, &g);
    g.loops = p.loop > 0 && !p.loop_count;
    a->game[slot] = g;
    OskCmd c = { .type = CMD_START, .slot = (u8)slot, .category = p.category, .reverb_send_pct = g.reverb_send_pct,
                 .loop = p.loop, .gen = g.gen, .loop_count = p.loop_count,
                 .cache = (s16)cache_slot, .stream = (s16)stream_slot,
                 .a = volume, .b = pan, .c = g.sent_pitch, .d = p.fade_in,
                 .e = p.loop_start_sec, .f = p.loop_end_sec };
    push(a, &c); /* space was checked above; this thread is the only producer */
    if (lpf < 0.999f) {
        OskCmd cg = { .type = CMD_GAIN, .slot = (u8)slot, .gen = g.gen, .cache = -1, .stream = -1, .a = volume, .b = pan, .c = lpf };
        push(a, &cg);
    }
    a->begun[a->begun_n++ % OSK_ARRAY_COUNT(a->begun)] = key;
    return (g.gen << 8) | (u32)slot;
}

u32 osk_audio_started(u64 *keys, u32 cap)
{
    const OskAudio *a = osk_audio_state;
    if (!a)
        return 0;
    for (u32 i = 0; i < cap; i++)
        keys[i] = i < a->begun_n && i < OSK_ARRAY_COUNT(a->begun) ? a->begun[(a->begun_n - 1u - i) % OSK_ARRAY_COUNT(a->begun)] : 0;
    return a->begun_n;
}

u64 osk_audio_desc_key(const OskSoundDesc *d, u32 i)
{
    const OskAudio *a = osk_audio_state;
    if (!a || !a->bank || !d || i >= d->file_count)
        return 0;
    const OskSoundBankHeader *h = (const OskSoundBankHeader *)a->bank;
    return (u64)d->first_file + d->file_count > h->file_count ? 0 : ((const u64 *)(a->bank + h->file_offset))[d->first_file + i];
}

static void send_stop(OskAudio *a, u32 slot)
{
    OskGameVoice *g = &a->game[slot];
    const OskCmd c = { .type = CMD_STOP, .slot = (u8)slot, .gen = g->gen, .cache = -1, .stream = -1, .a = g->stop_fade };
    g->stop_pending = !push(a, &c);
}

static void send_reverb(OskAudio *a)
{
    const OskAudioReverb *r = &a->reverb_game;
    const OskCmd c = { .type = CMD_REVERB, .cache = -1, .stream = -1,
                       .a = r->wet, .b = r->decay, .c = r->damping, .d = r->delay_ms,
                       .e = r->early_wet, .f = r->early_delay_ms, .g = r->diffusion, .h = r->transition_sec,
                       .i = r->hf_ref_hz, .j = r->hf_decay };
    a->reverb_pending = !push(a, &c);
}

static void send_pause(OskAudio *a)
{
    const OskCmd c = { .type = CMD_PAUSE, .gen = a->pause_game, .cache = -1, .stream = -1 };
    a->pause_pending = !push(a, &c);
}

void osk_audio_stop(OskVoice h, f32 fade)
{
    u32 slot;
    OskGameVoice *g = lookup(h, &slot);
    if (!g)
        return;
    g->stop_fade = fade;
    send_stop(osk_audio_state, slot);
    g->stopping = 1; /* first in line for stealing while it fades */
    g->priority = 0;
}

void osk_audio_set_volume(OskVoice h, f32 volume)
{
    u32 slot;
    OskGameVoice *g = lookup(h, &slot);
    if (g) {
        g->volume = volume;
        send_gain(osk_audio_state, slot);
    }
}

void osk_audio_set_pitch(OskVoice h, f32 pitch)
{
    u32 slot;
    OskGameVoice *g = lookup(h, &slot);
    if (g && g->pitch != pitch) {
        g->pitch = pitch;
        f32 ep = effective_pitch(osk_audio_state, g);
        OskCmd c = { .type = CMD_PITCH, .slot = (u8)slot, .gen = g->gen, .cache = -1, .stream = -1, .a = ep };
        if (push(osk_audio_state, &c))
            g->sent_pitch = ep;
    }
}

void osk_audio_set_position(OskVoice h, const f32 pos[3])
{
    u32 slot;
    OskGameVoice *g = lookup(h, &slot);
    if (g)
        memcpy(g->pos, pos, sizeof g->pos); /* applied by the next osk_audio_update */
}

void osk_audio_set_velocity(OskVoice h, const f32 vel[3])
{
    u32 slot;
    OskGameVoice *g = lookup(h, &slot);
    if (g) {
        if (vel) memcpy(g->vel, vel, sizeof g->vel);
        else memset(g->vel, 0, sizeof g->vel);
    }
}

void osk_audio_set_listener_velocity(const f32 vel[3])
{
    OskAudio *a = osk_audio_state;
    if (!a) return;
    if (vel) memcpy(a->listener_vel, vel, sizeof a->listener_vel);
    else memset(a->listener_vel, 0, sizeof a->listener_vel);
}

void osk_audio_set_doppler_scale(f32 scale)
{
    OskAudio *a = osk_audio_state;
    if (!a) return;
    a->doppler_scale = scale < 0.0f ? 0.0f : (scale > 4.0f ? 4.0f : scale);
}

static f32 db_to_lin(f32 db)
{
    if (db <= -99.0f) return 0.0f;
    if (db > 12.0f) db = 12.0f;
    return powf(10.0f, db * 0.05f);
}

void osk_audio_reverb_from_ssc(const OskSscReverb *src, OskAudioReverb *dst)
{
    if (!dst) return;
    memset(dst, 0, sizeof *dst);
    if (!src || src->decay_ms == 0 || src->room_filter_db <= -95)
        return;
    const f32 room_lin = db_to_lin((f32)src->room_filter_db), rt60 = (f32)src->decay_ms * 0.001f;
    dst->wet = fminf(1.0f, db_to_lin((f32)src->reverb_amp_db) * room_lin * osk_room_tail(rt60));
    dst->early_wet = fminf(1.0f, db_to_lin((f32)src->reflections_db) * room_lin);
    dst->decay = fminf(OSK_REVERB_DECAY_MAX, rt60);
    dst->early_delay_ms = (f32)src->reflect_delay_ms;
    dst->delay_ms = (f32)src->reflect_delay_ms + (f32)src->reverb_delay_ms; /* I3DL2: the tail comes that long after the first reflection */
    dst->damping = 1.0f - fminf(1.0f, db_to_lin((f32)src->room_hf_filter_db));
    dst->hf_ref_hz = (f32)src->hf_ref_hz;
    dst->hf_decay = (f32)src->decay_hf_ratio_pct * 0.01f;
    dst->diffusion = (f32)(src->diffusion_pct > 100 ? 100 : src->diffusion_pct) * 0.01f;
    dst->density = (f32)(src->density_pct > 100 ? 100 : src->density_pct) * 0.01f;
}

void osk_audio_set_reverb_transition_time(f32 seconds)
{
    OskAudio *a = osk_audio_state;
    if (!a) return;
    a->reverb_transition_sec = seconds < 0.0f ? 0.0f : (seconds > 30.0f ? 30.0f : seconds);
}

void osk_audio_set_reverb(const OskAudioReverb *rev)
{
    OskAudio *a = osk_audio_state;
    if (!a) return;
    OskAudioReverb r = { 0 };
    if (rev) {
        /* (the tests are written so that a NaN fails them and ends up as 0 or the default) */
        r.wet = !(rev->wet > 0.0f) ? 0.0f : (rev->wet > 1.0f ? 1.0f : rev->wet);
        r.decay = !(rev->decay > 0.05f) ? 0.05f : fminf(rev->decay, OSK_REVERB_DECAY_MAX);
        r.damping = !(rev->damping > 0.0f) ? 0.0f : fminf(rev->damping, 1.0f);
        r.delay_ms = !(rev->delay_ms > 0.0f) ? 0.0f : fminf(rev->delay_ms, 140.0f);
        r.early_wet = !(rev->early_wet > 0.0f) ? 0.0f : fminf(rev->early_wet, 1.0f);
        r.early_delay_ms = !(rev->early_delay_ms > 0.0f) ? 0.0f : fminf(rev->early_delay_ms, 70.0f);
        r.diffusion = !(rev->diffusion > 0.0f) ? 0.0f : fminf(rev->diffusion, 1.0f);
        r.density = !(rev->density > 0.0f) ? 0.0f : fminf(rev->density, 1.0f);
        r.hf_ref_hz = !(rev->hf_ref_hz > 200.0f) ? 5000.0f : fminf(rev->hf_ref_hz, 20000.0f);
        r.hf_decay = !(rev->hf_decay > 0.1f) ? (rev->hf_decay > 0.0f ? 0.1f : 1.0f) : fminf(rev->hf_decay, 1.0f);
        r.transition_sec = rev->transition_sec > 0.0f ? rev->transition_sec : 0.0f;
    }
    a->reverb_game = r;
    send_reverb(a);
}

void osk_audio_set_reverb_ssc(const OskSscReverb *revb, f32 transition_sec)
{
    OskAudio *a = osk_audio_state;
    if (!a) return;
    OskAudioReverb r;
    osk_audio_reverb_from_ssc(revb, &r);
    r.transition_sec = transition_sec >= 0.0f ? transition_sec : a->reverb_transition_sec;
    osk_audio_set_reverb(&r);
}

void osk_audio_get_reverb(OskAudioReverb *out)
{
    if (!out) return;
    if (osk_audio_state) *out = osk_audio_state->reverb_game;
    else memset(out, 0, sizeof *out);
}

void osk_audio_set_occlusion_fn(OskAudioOcclusionFn fn, void *user)
{
    OskAudio *a = osk_audio_state;
    if (!a) return;
    a->occ_fn = fn;
    a->occ_user = user;
    for (u32 i = 0; i < OSK_AUDIO_VOICES; i++) a->game[i].occ_at = 0;
}

void osk_audio_set_portal_occlusion(u32 portal_id, const f32 pos[3], f32 radius, f32 occlusion)
{
    OskAudio *a = osk_audio_state;
    if (!a || !pos) return;
    if (occlusion < 0.0f) occlusion = 0.0f;
    if (occlusion > 1.0f) occlusion = 1.0f;
    if (radius < 1.0f) radius = 64.0f;
    int free_i = -1;
    for (u32 i = 0; i < OSK_AUDIO_MAX_PORTALS; i++) {
        if (a->portals[i].active && a->portals[i].id == portal_id) {
            if (occlusion <= 0.001f) {
                a->portals[i].active = 0;
                if (a->portal_active_count) a->portal_active_count--;
                return;
            }
            memcpy(a->portals[i].pos, pos, sizeof a->portals[i].pos);
            a->portals[i].radius = radius;
            a->portals[i].occlusion = occlusion;
            return;
        }
        if (!a->portals[i].active && free_i < 0) free_i = (int)i;
    }
    if (occlusion <= 0.001f || free_i < 0) return;
    a->portals[free_i].id = portal_id;
    memcpy(a->portals[free_i].pos, pos, sizeof a->portals[free_i].pos);
    a->portals[free_i].radius = radius;
    a->portals[free_i].occlusion = occlusion;
    a->portals[free_i].active = 1;
    a->portal_active_count++;
}

void osk_audio_clear_portal_occlusions(void)
{
    OskAudio *a = osk_audio_state;
    if (!a) return;
    memset(a->portals, 0, sizeof a->portals);
    a->portal_active_count = 0;
}

f32 osk_audio_eval_portal_occlusion(const f32 listener_pos[3], const f32 emitter_pos[3])
{
    OskAudio *a = osk_audio_state;
    if (!a || !a->portal_active_count || !listener_pos || !emitter_pos) return 0.0f;
    const f32 dx = emitter_pos[0] - listener_pos[0];
    const f32 dy = emitter_pos[1] - listener_pos[1];
    const f32 dz = emitter_pos[2] - listener_pos[2];
    const f32 len2 = dx * dx + dy * dy + dz * dz;
    if (len2 < 1.0f) return 0.0f;
    const f32 inv_len2 = 1.0f / len2;
    f32 best = 0.0f;
    for (u32 i = 0; i < OSK_AUDIO_MAX_PORTALS; i++) {
        const OskAudioPortal *p = &a->portals[i];
        if (!p->active || p->occlusion <= best) continue;
        /* Segment-sphere intersection test between listener and emitter through closed room portal. */
        const f32 px = p->pos[0] - listener_pos[0];
        const f32 py = p->pos[1] - listener_pos[1];
        const f32 pz = p->pos[2] - listener_pos[2];
        const f32 t = (px * dx + py * dy + pz * dz) * inv_len2;
        if (t <= 0.02f || t >= 0.98f) continue;
        const f32 cx = px - t * dx, cy = py - t * dy, cz = pz - t * dz;
        const f32 d2 = cx * cx + cy * cy + cz * cz;
        if (d2 <= p->radius * p->radius) {
            best = p->occlusion;
        }
    }
    return best;
}

void osk_audio_set_snct_tree(const OskSscSoundCategory *cats, u32 count)
{
    OskAudio *a = osk_audio_state;
    if (!a) return;
    a->snct = cats;
    a->snct_count = count;
    for (u32 i = 0; i < OSK_AUDIO_MAX_SNCT; i++)
        a->snct_duck[i] = 1.0f;
}

void osk_audio_set_snct_duck(u32 snct_form_id, f32 scale)
{
    OskAudio *a = osk_audio_state;
    if (!a) return;
    int idx = find_snct_index(a, snct_form_id);
    if (idx < 0 || (u32)idx >= OSK_AUDIO_MAX_SNCT) return;
    if (!(scale > 0.0f)) scale = 0.0f;
    if (scale > 1.0f) scale = 1.0f;
    a->snct_duck[idx] = scale;
    osk_audio_update(NULL);
}

void osk_audio_set_sndr_links(const OskSscSndrLink *links, u32 link_count,
                              const OskSscSoundOutput *sopms, u32 sopm_count)
{
    OskAudio *a = osk_audio_state;
    if (!a) return;
    a->sndr_links = links;
    a->sndr_link_count = link_count;
    a->sopms = sopms;
    a->sopm_count = sopm_count;
}

void osk_audio_set_highlight_voice(OskVoice v)
{
    OskAudio *a = osk_audio_state;
    if (!a) return;
    a->highlight_voice = v;
    if (v) a->speech_overlap_rem = a->speech_overlap_sec;
    osk_audio_update(NULL);
}

void osk_audio_set_speech_atten(f32 non_highlight_db, f32 overlap_seconds)
{
    OskAudio *a = osk_audio_state;
    if (!a) return;
    if (non_highlight_db > 0.0f) non_highlight_db = -non_highlight_db;
    a->speech_atten_linear = db_to_lin(non_highlight_db);
    a->speech_overlap_sec = overlap_seconds < 0.0f ? 0.0f : overlap_seconds;
}

int osk_audio_is_playing(OskVoice h)
{
    u32 slot;
    return lookup(h, &slot) != NULL;
}

int osk_audio_voice_state(OskVoice h)
{
    OskAudio *a = osk_audio_state;
    if (!h)
        return OSK_VOICE_NONE;
    u32 slot;
    if (!a || !lookup(h, &slot))
        return OSK_VOICE_DONE;
    return atomic_load_explicit(&a->start_gen[slot], memory_order_acquire) == a->game[slot].gen ? OSK_VOICE_PLAYING
                                                                                                 : OSK_VOICE_PENDING;
}

f32 osk_audio_voice_level(OskVoice h)
{
    OskAudio *a = osk_audio_state;
    u32 slot;
    if (!a || !h || !lookup(h, &slot))
        return 0.0f;
    return (f32)atomic_load_explicit(&a->level[slot], memory_order_relaxed) * (1.0f / 32767.0f);
}

static f32 header_seconds(const OskSoundHeader *h, u32 payload_size)
{
    if (h->magic != OSK_SOUND_MAGIC || h->version != OSK_SOUND_VERSION || !h->sample_rate || !h->num_frames ||
        (u64)h->data_offset + h->data_size > payload_size)
        return -1.0f;
    return (f32)((double)h->num_frames / (double)h->sample_rate);
}

static f32 clip_duration(u64 key, int allow_io)
{
    OskAudio *a = osk_audio_state;
    if (!a || !key)
        return -1.0f;
    u32 h = (u32)(key ^ (key >> 29) ^ (key >> 47)) & (OSK_AUDIO_DUR_CACHE - 1);
    if (a->dur_cache[h].key == key)
        return a->dur_cache[h].seconds;
    OskAudioPak *pak;
    const OskAudioEntry *e = osk_audio_pak_find(key, &pak);
    if (!e || e->size < sizeof(OskSoundHeader))
        return -1.0f;
    f32 sec = -1.0f;
    for (u32 i = 0; i < OSK_AUDIO_CACHE_SLOTS; i++) { /* resident: no IO */
        OskCacheEntry *c = &a->cache[i];
        if (c->key == key && atomic_load_explicit(&c->state, memory_order_acquire) == CACHE_READY) {
            sec = header_seconds((const OskSoundHeader *)c->data, c->size);
            break;
        }
    }
    if (sec < 0.0f) {
        for (u32 i = 0; i < a->cfg.streams; i++) { /* active stream: header already read by IO thread */
            OskStream *s = &a->streams[i];
            if (atomic_load_explicit(&s->state, memory_order_acquire) == STREAM_ACTIVE &&
                s->pak == pak && s->offset == osk_audio_entry_offset(e) && s->size == e->size) {
                sec = header_seconds(&s->hdr, s->size);
                break;
            }
        }
    }
    if (sec < 0.0f) {
        if (!allow_io)
            return -1.0f;
        OskSoundHeader sh;
        if (osk_file_read_at(&pak->file, osk_audio_entry_offset(e), &sh, sizeof sh) != (s64)sizeof sh)
            return -1.0f;
        a->dur_reads++;
        sec = header_seconds(&sh, e->size);
    }
    if (sec >= 0.0f) {
        a->dur_cache[h].key = key;
        a->dur_cache[h].seconds = sec;
    }
    return sec;
}

f32 osk_audio_clip_duration(u64 key) { return clip_duration(key, 1); }

f32 osk_audio_clip_duration_cached(u64 key) { return clip_duration(key, 0); }

int osk_audio_clip_exists(u64 key)
{
    OskAudioPak *pak;
    return osk_audio_state && key && osk_audio_pak_find(key, &pak) != NULL;
}

void osk_audio_update(const OskAudioListener *listener)
{
    OskAudio *a = osk_audio_state;
    if (!a)
        return;
    if (a->highlight_voice) {
        const u64 now = osk_time_us();
        const f32 dt = a->last_update_us && now >= a->last_update_us ? (f32)(now - a->last_update_us) * 1e-6f : 0.0f;
        a->last_update_us = now;
        if (osk_audio_is_playing(a->highlight_voice)) {
            a->speech_overlap_rem = a->speech_overlap_sec;
        } else if (a->speech_overlap_rem > 0.0f) {
            a->speech_overlap_rem -= dt;
            if (a->speech_overlap_rem <= 0.0f) {
                a->speech_overlap_rem = 0.0f;
                a->highlight_voice = 0;
            }
        } else {
            a->highlight_voice = 0;
        }
    } else {
        a->last_update_us = 0;
    }
    if (listener)
        a->listener = *listener;
    a->updates++;
    /* Commands that found the queue full. Losing one would leave a sound looping, a room's echo outdoors or a
     * category silent for good, so they are sent again (gain and pitch repeat themselves below). */
    if (a->pause_pending)
        send_pause(a);
    if (a->reverb_pending || atomic_exchange_explicit(&a->room_lost, 0u, memory_order_acquire))
        send_reverb(a);
    for (u32 i = 0; i < OSK_AUDIO_VOICES; i++)
        if (slot_busy(a, i)) {
            if (a->game[i].stop_pending)
                send_stop(a, i);
            send_gain(a, i);
        }
}

void osk_audio_set_master_volume(f32 v)
{
    if (osk_audio_state) {
        osk_audio_state->master = v == v ? v : 1.0f; /* a NaN here would be silence for good */
        osk_audio_update(NULL);
    }
}

void osk_audio_set_category_volume(u32 category, f32 v)
{
    if (osk_audio_state && category < OSK_SCAT_COUNT) {
        osk_audio_state->category_volume[category] = v == v ? v : 1.0f;
        osk_audio_update(NULL);
    }
}

void osk_audio_set_category_duck(u32 category, f32 scale)
{
    OskAudio *a = osk_audio_state;
    if (!a || category >= OSK_SCAT_COUNT)
        return;
    if (scale != scale) scale = 1.0f;
    if (scale < 0.0f) scale = 0.0f;
    if (scale > 1.0f) scale = 1.0f;
    if (fabsf(s_cat_duck[category] - scale) < 1e-4f)
        return;
    s_cat_duck[category] = scale;
    for (u32 i = 0; i < OSK_AUDIO_VOICES; i++)
        if (slot_busy(a, i) && a->game[i].category == category)
            send_gain(a, i);
}

void osk_audio_set_underwater(f32 depth)
{
    OskAudio *a = osk_audio_state;
    if (!a)
        return;
    if (!(depth > 0.0f)) depth = 0.0f;
    if (depth > 1.0f) depth = 1.0f;
    if (fabsf(s_underwater - depth) < 1e-4f)
        return;
    s_underwater = depth;
    for (u32 i = 0; i < OSK_AUDIO_VOICES; i++)
        if (slot_busy(a, i) && a->game[i].category != OSK_SCAT_UI && a->game[i].category != OSK_SCAT_MUSIC)
            send_gain(a, i);
}

void osk_audio_set_paused(u32 mask)
{
    if (!osk_audio_state)
        return;
    osk_audio_state->pause_game = mask;
    send_pause(osk_audio_state);
}

/* ---- music ---- */

OskVoice osk_audio_music_play_looped(u64 key, f32 fade_in, f32 fade_out,
                                     f32 loop_start_sec, f32 loop_end_sec, u32 loop_count)
{
    OskAudio *a = osk_audio_state;
    if (!a)
        return 0;
    if (a->music_key == key && osk_audio_is_playing(a->music))
        return a->music;
    OskPlayParams p;
    osk_audio_default_params(&p);
    p.category = OSK_SCAT_MUSIC;
    p.priority = 255;
    p.stream = 1;
    p.loop = (loop_end_sec > loop_start_sec) ? 1 : 0;
    p.loop_start_sec = loop_start_sec;
    p.loop_end_sec = loop_end_sec;
    p.loop_count = loop_count;
    p.fade_in = fade_in;
    OskVoice v = osk_audio_play(key, &p);
    if (!v)
        return 0; /* keep the old track rather than going silent */
    osk_audio_stop(a->music, fade_out);
    a->music = v;
    a->music_key = key;
    return v;
}

OskVoice osk_audio_music_play_ex(u64 key, f32 fade_in, f32 fade_out, int loop)
{
    OskAudio *a = osk_audio_state;
    if (!a)
        return 0;
    if (a->music_key == key && osk_audio_is_playing(a->music))
        return a->music;
    OskPlayParams p;
    osk_audio_default_params(&p);
    p.category = OSK_SCAT_MUSIC;
    p.priority = 255;
    p.stream = 1;
    p.loop = loop ? 1 : 0;
    p.fade_in = fade_in;
    OskVoice v = osk_audio_play(key, &p);
    if (!v)
        return 0; /* keep the old track rather than going silent */
    osk_audio_stop(a->music, fade_out);
    a->music = v;
    a->music_key = key;
    return v;
}

OskVoice osk_audio_music_play(u64 key, f32 crossfade, int loop)
{
    return osk_audio_music_play_ex(key, crossfade, crossfade, loop);
}

void osk_audio_music_stop(f32 fade)
{
    OskAudio *a = osk_audio_state;
    if (!a)
        return;
    osk_audio_stop(a->music, fade);
    a->music = 0;
    a->music_key = 0;
}

/* ---- descriptors ---- */

static const OskSoundDesc *bank_descs(const OskAudio *a, const OskSoundBankHeader **h)
{
    *h = (const OskSoundBankHeader *)a->bank;
    return (const OskSoundDesc *)(a->bank + (*h)->desc_offset);
}

static const OskSoundDesc *desc_by_form(const OskSoundDesc *d, u32 n, u32 form)
{
    u32 lo = 0, hi = n;
    while (lo < hi) {
        u32 mid = lo + (hi - lo) / 2;
        if (d[mid].form_id < form)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo < n && d[lo].form_id == form ? &d[lo] : NULL;
}

const OskSoundDesc *osk_audio_find_desc(u32 form)
{
    OskAudio *a = osk_audio_state;
    if (!a || !a->bank)
        return NULL;
    const OskSoundBankHeader *h;
    const OskSoundDesc *d = bank_descs(a, &h);
    const OskSoundDesc *hit = desc_by_form(d, h->desc_count, form);
    if (hit)
        return hit;
    const OskSoundAlias *al = (const OskSoundAlias *)(a->bank + h->alias_offset);
    u32 lo = 0, hi = h->alias_count;
    while (lo < hi) {
        u32 mid = lo + (hi - lo) / 2;
        if (al[mid].soun_form_id < form)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo < h->alias_count && al[lo].soun_form_id == form && al[lo].desc_index < h->desc_count
               ? &d[al[lo].desc_index]
               : NULL;
}

const OskSoundDesc *osk_audio_find_desc_by_name(const char *name)
{
    OskAudio *a = osk_audio_state;
    if (!a || !a->bank)
        return NULL;
    const OskSoundBankHeader *h;
    const OskSoundDesc *d = bank_descs(a, &h);
    u32 hash = osk_sound_name_hash(name);
    for (u32 i = 0; i < h->desc_count; i++)
        if (d[i].edid_hash == hash)
            return &d[i];
    return NULL;
}

static f32 rand01(OskAudio *a)
{
    a->rng ^= a->rng << 13;
    a->rng ^= a->rng >> 17;
    a->rng ^= a->rng << 5;
    return (f32)(a->rng >> 8) * (1.0f / 16777216.0f);
}

static OskVoice play_desc(const OskSoundDesc *d, const f32 pos[3], f32 volume, f32 fade_in, int once)
{
    OskAudio *a = osk_audio_state;
    if (!a || !a->bank || !d || !d->file_count)
        return 0;
    const OskSoundBankHeader *h = (const OskSoundBankHeader *)a->bank;
    if ((u64)d->first_file + d->file_count > h->file_count)
        return 0;
    const u64 *files = (const u64 *)(a->bank + h->file_offset);
    u32 pick = (u32)(rand01(a) * (f32)d->file_count);
    if (pick >= d->file_count)
        pick = d->file_count - 1u;

    OskPlayParams p;
    osk_audio_default_params(&p);
    f32 db = (f32)d->static_atten_cdb * 0.01f + (f32)d->db_var * rand01(a);
    p.volume = volume * powf(10.0f, -db / 20.0f);
    p.pitch = 1.0f + ((f32)d->freq_shift_pct + (f32)d->freq_var_pct * (rand01(a) * 2.0f - 1.0f)) * 0.01f;
    p.category = d->category;
    p.priority = d->priority;
    p.loop = !once && (d->flags & OSK_SDESC_LOOP) ? 1 : 0;
    p.fade_in = fade_in;
    /* SOPM reverb send % from OskSoundDesc.reserved (1..101 -> 0..100%) or soundscape OSX1 link table. */
    if (d->reserved >= 1u && d->reserved <= 101u)
        p.reverb_send_enc = d->reserved;
    if (a->sndr_links && a->sndr_link_count) {
        u32 lo = 0, hi = a->sndr_link_count;
        while (lo < hi) {
            u32 mid = lo + (hi - lo) / 2;
            if (a->sndr_links[mid].sndr_form_id < d->form_id) lo = mid + 1;
            else hi = mid;
        }
        if (lo < a->sndr_link_count && a->sndr_links[lo].sndr_form_id == d->form_id) {
            const OskSscSndrLink *lk = &a->sndr_links[lo];
            if (lk->snct_index < a->snct_count)
                p.snct_form_id = a->snct[lk->snct_index].form_id;
            if (!p.reverb_send_enc && lk->sopm_index < a->sopm_count) {
                const u8 pct = a->sopms[lk->sopm_index].reverb_send_pct;
                p.reverb_send_enc = (u8)((pct > 100u ? 100u : pct) + 1u);
            }
        }
    }
    if (pos && (d->flags & OSK_SDESC_3D)) {
        p.positional = 1;
        memcpy(p.pos, pos, sizeof p.pos);
        p.atten.min_distance = d->min_distance;
        p.atten.max_distance = d->max_distance;
        memcpy(p.atten.curve, d->curve, sizeof p.atten.curve);
    }
    const OskVoice v = osk_audio_play(files[d->first_file + pick], &p);
    u32 slot;
    OskGameVoice *g = lookup(v, &slot);
    if (g) g->sndr = d->form_id;
    return v;
}

OskVoice osk_audio_play_desc(const OskSoundDesc *d, const f32 pos[3], f32 volume) { return play_desc(d, pos, volume, 0.0f, 0); }
OskVoice osk_audio_play_desc_once(const OskSoundDesc *d, const f32 pos[3], f32 volume) { return play_desc(d, pos, volume, 0.0f, 1); }
OskVoice osk_audio_play_desc_ex(const OskSoundDesc *d, const f32 pos[3], f32 volume, f32 fade_in) { return play_desc(d, pos, volume, fade_in, 0); }

u32 osk_audio_loops(OskAudioLoop *out, u32 cap)
{
    const OskAudio *a = osk_audio_state;
    u32 n = 0;
    for (u32 i = 0; a && i < OSK_ARRAY_COUNT(a->game); i++) {
        const OskGameVoice *g = &a->game[i];
        const OskVoice v = (g->gen << 8) | i;
        u32 slot;
        if (!g->loops || g->stopping || !lookup(v, &slot)) continue;
        if (n < cap) {
            out[n] = (OskAudioLoop){v, g->sndr, {g->pos[0], g->pos[1], g->pos[2]}, g->category, g->positional};
        }
        n++;
    }
    return n;
}

void osk_audio_get_stats(OskAudioStats *out)
{
    OskAudio *a = osk_audio_state;
    memset(out, 0, sizeof *out);
    if (!a)
        return;
    out->active_voices = atomic_load(&a->active);
    for (u32 i = 0; i < a->cfg.streams; i++)
        out->active_streams += atomic_load(&a->streams[i].state) != STREAM_FREE;
    out->underruns = atomic_load(&a->underruns);
    out->dropped_commands = atomic_load(&a->dropped);
    out->rejected_plays = atomic_load(&a->rejected);
    out->stolen_voices = atomic_load(&a->stolen);
    out->load_errors = atomic_load(&a->load_errors);
    out->device_errors = atomic_load(&a->device_errors);
    out->grains = atomic_load(&a->grains);
    out->mix_us_last = atomic_load(&a->mix_last);
    out->mix_us_peak = atomic_load(&a->mix_peak);
    out->mix_us_total = atomic_load(&a->mix_total);
    for (u32 i = 0; i < OSK_AUDIO_CACHE_SLOTS; i++)
        if (atomic_load(&a->cache[i].state) != CACHE_FREE) {
            out->cache_sounds++;
            out->cache_bytes += a->cache[i].size;
        }
    OskHeapStats hs;
    osk_heap_stats(a->heap, &hs);
    out->memory_used = (u32)hs.used;
    out->memory_bytes = (u32)a->block.size;
    out->healed = atomic_load(&a->healed);
    out->clip_header_reads = a->dur_reads;
}
