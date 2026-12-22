/* Pack mounting and the low-priority IO thread (resident loads, stream refills). */
#include "audio/audio_internal.h"
#include "core/log.h"

#include <string.h>

#define TOC_PART 512u /* entries read at once */

OskResult osk_audio_mount(const char *path)
{
    OskAudio *a = osk_audio_state;
    if (!a || a->pak_count >= OSK_AUDIO_MAX_PAKS)
        return OSK_ERR_GENERIC;
    OskAudioPak *p = &a->paks[a->pak_count];
    OskResult r = osk_file_open(&p->file, path);
    if (r != OSK_OK) {
        OSK_LOGE("audio: cannot open %s (%d)", path, r);
        return r;
    }
    OskPakHeader h;
    if (osk_file_read_at(&p->file, 0, &h, sizeof h) != (s64)sizeof h || h.magic != OSK_PAK_MAGIC ||
        h.version != OSK_PAK_VERSION || h.toc_offset > p->file.size ||
        (u64)h.entry_count * sizeof(OskPakEntry) > p->file.size - h.toc_offset) {
        OSK_LOGE("audio: %s is not an OSKP v1 pack", path);
        osk_file_close(&p->file);
        return OSK_ERR_FORMAT;
    }
    p->toc = osk_heap_alloc(a->heap, h.entry_count ? (size_t)h.entry_count * sizeof *p->toc : 1, 16);
    OskPakEntry *part = p->toc ? osk_heap_alloc(a->heap, TOC_PART * sizeof *part, 16) : NULL;
    if (!part) {
        OSK_LOGE("audio: no memory for the TOC of %s (%u entries)", path, (unsigned)h.entry_count);
        r = OSK_ERR_NOMEM;
    }
    for (u32 i = 0; r == OSK_OK && i < h.entry_count; i += TOC_PART) {
        const u32 n = h.entry_count - i < TOC_PART ? h.entry_count - i : TOC_PART;
        if (osk_file_read_at(&p->file, h.toc_offset + (u64)i * sizeof *part, part, n * sizeof *part) != (s64)(n * sizeof *part))
            r = OSK_ERR_IO;
        for (u32 k = 0; r == OSK_OK && k < n; k++) {
            const u64 block = part[k].offset / OSK_PAK_DATA_ALIGN;
            if (part[k].offset % OSK_PAK_DATA_ALIGN || block > 0xffffffffu) {
                OSK_LOGE("audio: %s: entry %u is not where a pack may have it", path, (unsigned)(i + k));
                r = OSK_ERR_FORMAT;
            }
            p->toc[i + k] = (OskAudioEntry){ part[k].key, (u32)block, part[k].size };
        }
    }
    if (part)
        osk_heap_free(a->heap, part);
    if (r != OSK_OK) {
        if (p->toc)
            osk_heap_free(a->heap, p->toc);
        p->toc = NULL;
        osk_file_close(&p->file);
        return r;
    }
    p->count = h.entry_count;
    a->pak_count++;
    memset(a->dur_cache, 0, sizeof a->dur_cache); /* a later pack may shadow a cached key */

    OskAudioPak *owner;
    const OskAudioEntry *e = osk_audio_pak_find(OSK_SOUND_BANK_KEY, &owner);
    if (e && owner == p && !a->bank && e->size >= sizeof(OskSoundBankHeader)) {
        u8 *bank = osk_heap_alloc(a->heap, e->size, 16);
        const OskSoundBankHeader *bh = (const OskSoundBankHeader *)bank;
        if (bank && osk_file_read_at(&p->file, osk_audio_entry_offset(e), bank, e->size) == (s64)e->size &&
            bh->magic == OSK_SOUND_BANK_MAGIC && bh->version == OSK_SOUND_BANK_VERSION &&
            (u64)bh->desc_offset + (u64)bh->desc_count * sizeof(OskSoundDesc) <= e->size &&
            (u64)bh->file_offset + (u64)bh->file_count * 8u <= e->size &&
            (u64)bh->alias_offset + (u64)bh->alias_count * sizeof(OskSoundAlias) <= e->size) {
            a->bank = bank;
        } else {
            OSK_LOGE("audio: descriptor bank in %s not loaded", path);
            if (bank)
                osk_heap_free(a->heap, bank);
        }
    }
    OSK_LOGI("audio: mounted %s (%u entries)", path, (unsigned)p->count);
    return OSK_OK;
}

const OskAudioEntry *osk_audio_pak_find(u64 key, OskAudioPak **pak)
{
    OskAudio *a = osk_audio_state;
    for (u32 i = a->pak_count; i-- > 0;) {
        OskAudioPak *p = &a->paks[i];
        u32 lo = 0, hi = p->count;
        while (lo < hi) {
            u32 mid = lo + (hi - lo) / 2;
            if (p->toc[mid].key < key)
                lo = mid + 1;
            else
                hi = mid;
        }
        if (lo < p->count && p->toc[lo].key == key) {
            if (pak)
                *pak = p;
            return &p->toc[lo];
        }
    }
    return NULL;
}

void *osk_audio_load_blob(u64 key, u32 *size)
{
    OskAudio *a = osk_audio_state;
    OskAudioPak *pak;
    const OskAudioEntry *e = a ? osk_audio_pak_find(key, &pak) : NULL;
    if (!e || !e->size)
        return NULL;
    void *mem = osk_heap_alloc(a->heap, e->size, 16);
    if (!mem) {
        OSK_LOGE("audio: no memory for a %u-byte table", (unsigned)e->size);
        return NULL;
    }
    if (osk_file_read_at(&pak->file, osk_audio_entry_offset(e), mem, e->size) != (s64)e->size) {
        osk_heap_free(a->heap, mem);
        return NULL;
    }
    *size = e->size;
    return mem;
}

void osk_audio_free_blob(void *blob)
{
    if (blob && osk_audio_state)
        osk_heap_free(osk_audio_state->heap, blob);
}

int osk_audio_header_valid(const OskSoundHeader *h, u32 size)
{
    if (h->magic != OSK_SOUND_MAGIC || h->version != OSK_SOUND_VERSION || h->codec != OSK_SOUND_IMA_ADPCM)
        return 0;
    if (h->channels < 1 || h->channels > OSK_SOUND_MAX_CHANNELS || h->sample_rate < 4000 || h->sample_rate > 48000)
        return 0;
    if (h->block_bytes < 8 || h->block_bytes > OSK_SOUND_BLOCK_BYTES || h->block_frames != (h->block_bytes - 4) * 2)
        return 0;
    if (!h->num_frames || h->data_offset < sizeof *h || (u64)h->data_offset + h->data_size > size)
        return 0;
    u64 blocks = ((u64)h->num_frames + h->block_frames - 1) / h->block_frames;
    if (blocks * h->block_bytes * h->channels > h->data_size)
        return 0;
    if ((h->flags & OSK_SOUND_F_LOOP) && (h->loop_start >= h->loop_end || h->loop_end > h->num_frames))
        return 0;
    return 1;
}

static int stream_read(void *user, u32 offset, void *dst, u32 bytes)
{
    OskStream *s = user;
    return osk_file_read_at(&s->pak->file, s->offset + s->hdr.data_offset + offset, dst, bytes) == (s64)bytes;
}

static int open_stream(OskAudio *a, OskStream *s)
{
    if (s->size < sizeof s->hdr ||
        osk_file_read_at(&s->pak->file, s->offset, &s->hdr, sizeof s->hdr) != (s64)sizeof s->hdr ||
        !osk_audio_header_valid(&s->hdr, s->size))
        return 0;
    const OskSoundHeader *h = &s->hdr;
    int loop = s->loop_override < 0 ? (h->flags & OSK_SOUND_F_LOOP) != 0 : s->loop_override;
    u32 loop_start = (h->flags & OSK_SOUND_F_LOOP) ? h->loop_start : 0;
    u32 loop_end = (h->flags & OSK_SOUND_F_LOOP) ? h->loop_end : h->num_frames;
    /* MUST LNAM mid-track loop cue point override (seconds -> frames). */
    if (s->loop_end_sec > s->loop_start_sec && h->sample_rate > 0) {
        u32 ls = (u32)(s->loop_start_sec * (f32)h->sample_rate + 0.5f);
        u32 le = (u32)(s->loop_end_sec * (f32)h->sample_rate + 0.5f);
        if (le > h->num_frames) le = h->num_frames;
        if (ls < le) {
            loop = 1;
            loop_start = ls;
            loop_end = le;
        }
    }
    u32 total = (h->num_frames + h->block_frames - 1) / h->block_frames;
    if (!osk_stream_ring_init(&s->ring, s->buf, a->cfg.stream_chunk_bytes, a->cfg.stream_chunks,
                              (u32)h->block_bytes * h->channels, total, loop, loop_start / h->block_frames,
                              (loop_end - 1) / h->block_frames + 1))
        return 0;
    osk_stream_ring_set_loop_count(&s->ring, s->loop_count); /* the mixer leaves the loop after as many passes */
    return 1;
}

int osk_audio_pump_io(void)
{
    OskAudio *a = osk_audio_state;
    int reads = 0;

    /* Streams first: they have deadlines. One chunk per stream per pass. */
    for (u32 i = 0; i < a->cfg.streams; i++) {
        OskStream *s = &a->streams[i];
        int state = atomic_load_explicit(&s->state, memory_order_acquire);
        if (state == STREAM_FREE)
            continue;
        if (atomic_load_explicit(&s->released, memory_order_acquire)) {
            atomic_store_explicit(&s->state, STREAM_FREE, memory_order_release);
            continue;
        }
        if (state == STREAM_REQUESTED) {
            int ok = open_stream(a, s) && osk_stream_ring_fill(&s->ring, stream_read, s) >= 0;
            if (!ok)
                atomic_fetch_add(&a->load_errors, 1);
            atomic_store_explicit(&s->state, ok ? STREAM_ACTIVE : STREAM_FAILED, memory_order_release);
            reads++;
        } else if (state == STREAM_ACTIVE) {
            int r = osk_stream_ring_fill(&s->ring, stream_read, s);
            if (r < 0) {
                atomic_fetch_add(&a->load_errors, 1);
                atomic_store_explicit(&s->state, STREAM_FAILED, memory_order_release);
            }
            reads += r > 0;
        }
    }

    /* At most one resident load per pass so stream refills are never held up by a burst. */
    for (u32 i = 0; i < OSK_AUDIO_CACHE_SLOTS; i++) {
        OskCacheEntry *c = &a->cache[i];
        if (atomic_load_explicit(&c->state, memory_order_acquire) != CACHE_LOADING)
            continue;
        int ok = osk_file_read_at(&c->pak->file, c->offset, c->data, c->size) == (s64)c->size &&
                 c->size >= sizeof(OskSoundHeader) && osk_audio_header_valid((const OskSoundHeader *)c->data, c->size);
        if (!ok)
            atomic_fetch_add(&a->load_errors, 1);
        atomic_store_explicit(&c->state, ok ? CACHE_READY : CACHE_FAILED, memory_order_release);
        reads++;
        break;
    }
    return reads;
}

int osk_audio_io_thread(void *arg)
{
    OskAudio *a = arg;
    while (!atomic_load(&a->quit)) {
        if (!osk_audio_pump_io())
            osk_sem_wait_timeout(&a->io_wake, 20000);
    }
    return 0;
}
