/* See music.h. */
#include "audio/music.h"
#include "core/log.h"

#include <math.h>
#include <string.h>

#define MUS_MAX 24          /* types wanted or still sounding */
#define MUS_LAYERS 3
#define MUS_CYCLE 64
#define DUCK_SECONDS 6.0f   /* fMusicDuckingSeconds:Audio */
#define UNDUCK_SECONDS 8.0f /* fMusicUnDuckingSeconds:Audio */
#define FINALE_IN 3.0f      /* fMusicFinaleCrossFadeTimeIn:Audio */
#define FINALE_OUT 6.0f     /* fMusicFinaleCrossFadeTimeOut:Audio */
#define ABRUPT_SECONDS 0.5f
#define START_PATIENCE 5.0f /* seconds a track waits for its data or a free stream before it counts as played */

enum { ST_NEW = 0, ST_PLAY = 1, ST_FINISH = 3, ST_DONE = 4 };

typedef struct Leaf { /* one single or silent track */
    u32 track;
    OskVoice voice, finale;
    f32 t, wait, cue;
    u8 state;
} Leaf;

typedef struct Playing { /* one music type */
    u32 type;
    u32 track; /* chosen entry of the type's list (single, silent or palette) */
    Leaf leaf[MUS_LAYERS];
    f32 palette_t, gain, gain_to, gain_rate, sent;
    u32 order; /* when it was added */
    u8 used, wanted, state, over, palette, cycle_n;
    u8 cycle[MUS_CYCLE];
} Playing;

static struct {
    OskMusicTable t;
    Playing p[MUS_MAX];
    Playing *cur;
    u32 order;
    u64 rng, hb;
    int dragon;
    u32 started, silences;
} M;

static f32 rnd(void)
{
    M.rng ^= M.rng << 13;
    M.rng ^= M.rng >> 7;
    M.rng ^= M.rng << 17;
    return (f32)(M.rng >> 40) * (1.0f / 16777216.0f);
}
static u32 pick(u32 n) { u32 i = (u32)(rnd() * (f32)n); return i < n ? i : n - 1; }
static u32 ref_at(u32 i) { return i < M.t.ref_count ? M.t.refs[i] : OSK_SSC_NONE; }

static const OskSscMusicCues *cues_of(u32 track)
{
    u32 lo = 0, hi = M.t.cue_count;
    while (lo < hi) {
        const u32 mid = lo + (hi - lo) / 2;
        if (M.t.cues[mid].track_index < track) lo = mid + 1;
        else hi = mid;
    }
    if (lo >= M.t.cue_count || M.t.cues[lo].track_index != track) return NULL;
    const OskSscMusicCues *c = &M.t.cues[lo];
    return c->cue_count && (u64)c->first_cue + c->cue_count <= M.t.cue_time_count ? c : NULL;
}

static const OskSscTrackLoop *loop_of(u32 track)
{
    for (u32 i = 0; i < M.t.loop_count; i++) /* one in the whole game */
        if (M.t.loops[i].track_index == track) return &M.t.loops[i];
    return NULL;
}

static int usable(u32 t, int inside)
{
    if (t >= M.t.track_count) return 0;
    const OskSscTrack *k = &M.t.tracks[t];
    if (!(k->hour_mask & M.hb)) return 0;
    if ((k->flags & OSK_SSC_TRK_DRAGON) && !M.dragon) return 0;
    if ((k->flags & OSK_SSC_TRK_NO_DRAGON) && M.dragon) return 0;
    if (k->type == OSK_SSC_TRK_SINGLE) return k->key && !(k->flags & OSK_SSC_TRK_MISSING);
    if (k->type == OSK_SSC_TRK_SILENT) return 1;
    if (inside) return 0;
    for (u32 i = 0; i < k->child_count; i++)
        if (usable(ref_at(k->first_child + i), 1)) return 1;
    return 0;
}

/* ---- one track */
static OskVoice voice_start(u64 key, f32 volume, f32 fade_in, const OskSscTrackLoop *lp)
{
    OskPlayParams p;
    osk_audio_default_params(&p);
    p.category = OSK_SCAT_MUSIC;
    p.priority = 255;
    p.stream = 1;
    p.loop = 0;
    p.volume = volume;
    p.fade_in = fade_in;
    if (lp && lp->loop_end_sec > lp->loop_begin_sec) {
        p.loop = 1;
        p.loop_start_sec = lp->loop_begin_sec;
        p.loop_end_sec = lp->loop_end_sec;
        p.loop_count = lp->loop_count;
    }
    return osk_audio_play(key, &p);
}

static void leaf_try(Leaf *l, f32 gain)
{
    const OskSscTrack *k = &M.t.tracks[l->track];
    l->voice = voice_start(k->key, gain, 0.0f, loop_of(l->track));
    if (l->voice) M.started++;
}

static void leaf_start(Leaf *l, u32 track, f32 gain)
{
    memset(l, 0, sizeof *l);
    l->track = track;
    l->state = ST_PLAY;
    if (M.t.tracks[track].type == OSK_SSC_TRK_SILENT) M.silences++;
    else leaf_try(l, gain);
}

static void leaf_silence(Leaf *l, f32 fade)
{
    osk_audio_stop(l->voice, fade);
    osk_audio_stop(l->finale, fade);
    l->voice = l->finale = 0;
    l->state = ST_DONE;
}

static void leaf_finish(Leaf *l, int abrupt, f32 fade)
{
    if (l->state == ST_DONE || l->state == ST_NEW || (l->state == ST_FINISH && !abrupt)) return;
    const OskSscMusicCues *c = abrupt || !l->voice ? NULL : cues_of(l->track);
    if (!c) {
        leaf_silence(l, abrupt ? ABRUPT_SECONDS : fade);
        return;
    }
    l->cue = -1.0f; /* past the last one: the track's own ending */
    for (u32 i = 0; i < c->cue_count && l->cue < 0.0f; i++)
        if (M.t.cue_times[c->first_cue + i] >= l->t) l->cue = M.t.cue_times[c->first_cue + i];
    l->state = ST_FINISH;
}

static void leaf_clock(Leaf *l, f32 dt, f32 gain)
{
    if (l->state != ST_PLAY && l->state != ST_FINISH) return;
    const OskSscTrack *k = &M.t.tracks[l->track];
    if (k->type == OSK_SSC_TRK_SILENT) {
        l->t += dt;
        if (l->t >= k->duration) l->state = ST_DONE;
        return;
    }
    if (!l->voice && !l->finale) { /* no stream was free, or no data */
        const int second = (int)l->wait;
        l->wait += dt;
        if (l->wait > START_PATIENCE) l->state = ST_DONE;
        else if ((int)l->wait != second) leaf_try(l, gain);
        return;
    }
    if (osk_audio_voice_state(l->voice) == OSK_VOICE_PLAYING) l->t += dt;
    if (l->state == ST_FINISH && l->cue >= 0.0f && l->t >= l->cue) {
        const OskSscMusicCues *c = cues_of(l->track);
        l->cue = -1.0f;
        osk_audio_stop(l->voice, FINALE_OUT);
        if (c && c->finale_key) l->finale = voice_start(c->finale_key, gain, FINALE_IN, NULL);
    }
    if (osk_audio_is_playing(l->voice) || osk_audio_is_playing(l->finale)) return;
    if (l->t > 0.0f) l->state = ST_DONE;
    else l->voice = 0; /* its data could not be read: again in a second */
}

/* ---- one type */
static f32 duck_gain(u16 cdb) { return cdb >= 9000u ? 0.0f : powf(10.0f, (f32)cdb * -0.0005f); }

static void set_gain(Playing *p)
{
    if (p->gain == p->sent) return;
    p->sent = p->gain;
    for (u32 i = 0; i < MUS_LAYERS; i++) {
        osk_audio_set_volume(p->leaf[i].voice, p->gain);
        osk_audio_set_volume(p->leaf[i].finale, p->gain);
    }
}

static void gain_ramp(Playing *p, f32 to, f32 seconds)
{
    p->gain_to = to;
    p->gain_rate = fabsf(to - p->gain) / seconds;
}

/* A random usable entry, another than the last if there is a choice. */
static u32 random_entry(u32 first, u32 count, u32 last, int inside)
{
    u32 cand[MUS_CYCLE], n = 0;
    for (u32 i = 0; i < count && n < MUS_CYCLE; i++) {
        const u32 t = ref_at(first + i);
        if (t != last && usable(t, inside)) cand[n++] = t;
    }
    if (n) return cand[pick(n)];
    return usable(last, inside) ? last : OSK_SSC_NONE;
}

/* Layer `i` of the palette: its part of the child list, split at the empty entries. */
static u32 layer_entry(const OskSscTrack *pal, u32 i, u32 last)
{
    u32 a = 0, layer = 0;
    for (u32 k = 0; k <= pal->child_count; k++) {
        if (k < pal->child_count && ref_at(pal->first_child + k) != OSK_SSC_NONE) continue;
        if (layer++ == i) return random_entry(pal->first_child + a, k - a, last, 1);
        a = k + 1;
    }
    return OSK_SSC_NONE;
}

static void type_silence(Playing *p, f32 fade)
{
    for (u32 i = 0; i < MUS_LAYERS; i++) leaf_silence(&p->leaf[i], fade);
    p->state = ST_DONE;
}

static void type_play(Playing *p)
{
    const OskSscMusicType *m = &M.t.types[p->type];
    u32 t = OSK_SSC_NONE;
    if (m->flags & OSK_SSC_MUSF_CYCLE) {
        const u32 n = m->track_count < MUS_CYCLE ? m->track_count : MUS_CYCLE;
        if (p->cycle_n != n) {
            p->cycle_n = (u8)n;
            for (u32 i = 0; i < n; i++) p->cycle[i] = (u8)i;
            if (!(m->flags & OSK_SSC_MUSF_KEEP_ORDER))
                for (u32 i = n; i > 1; i--) {
                    const u32 k = pick(i);
                    const u8 x = p->cycle[i - 1];
                    p->cycle[i - 1] = p->cycle[k];
                    p->cycle[k] = x;
                }
        }
        for (u32 i = 0; i < n; i++) {
            const u8 e = p->cycle[i];
            if (!usable(ref_at(m->first_track + e), 0)) continue;
            t = ref_at(m->first_track + e);
            memmove(p->cycle + i, p->cycle + i + 1, n - 1 - i);
            p->cycle[n - 1] = e;
            break;
        }
    } else {
        t = random_entry(m->first_track, m->track_count, p->track, 0);
    }
    p->track = t;
    p->palette_t = 0.0f;
    if (t == OSK_SSC_NONE) {
        p->state = ST_NEW; /* nothing for this hour: looked at again every frame */
        return;
    }
    p->state = ST_PLAY;
    p->palette = M.t.tracks[t].type == OSK_SSC_TRK_PALETTE;
    if (p->palette) {
        for (u32 i = 0; i < MUS_LAYERS; i++) {
            const u32 c = layer_entry(&M.t.tracks[t], i, OSK_SSC_NONE);
            memset(&p->leaf[i], 0, sizeof p->leaf[i]);
            if (c != OSK_SSC_NONE) leaf_start(&p->leaf[i], c, p->gain);
        }
    } else {
        leaf_start(&p->leaf[0], t, p->gain);
    }
    OSK_LOGI("music: %s / %s", m->name, M.t.tracks[t].name);
}

static void type_finish(Playing *p, int abrupt, f32 fade)
{
    if (p->state != ST_PLAY) {
        if (p->state == ST_NEW) p->state = ST_DONE;
        return;
    }
    for (u32 i = 0; i < MUS_LAYERS; i++) leaf_finish(&p->leaf[i], abrupt, fade);
    p->state = abrupt || (!p->palette && p->leaf[0].state == ST_DONE) ? ST_DONE : ST_FINISH;
}

/* Time passes for every type, on top or not. */
static void type_clock(Playing *p, f32 dt)
{
    if (p->gain != p->gain_to) {
        const f32 d = p->gain_rate * dt;
        p->gain = p->gain < p->gain_to ? fminf(p->gain + d, p->gain_to) : fmaxf(p->gain - d, p->gain_to);
    }
    p->palette_t += dt;
    for (u32 i = 0; i < MUS_LAYERS; i++) leaf_clock(&p->leaf[i], dt, p->gain);
    set_gain(p);
}

/* Only the type on top goes on to its next track. */
static void type_advance(Playing *p, int leaving)
{
    const OskSscMusicType *m = &M.t.types[p->type];
    if (p->state == ST_NEW) {
        type_play(p);
        return;
    }
    if (p->state == ST_DONE) return;
    const OskSscTrack *k = &M.t.tracks[p->track];
    int done = 0;
    if (p->palette) {
        const f32 len = k->duration > 1.0f ? k->duration : 120.0f;
        if (p->state == ST_PLAY) {
            for (u32 i = 0; i < MUS_LAYERS; i++) {
                if (p->leaf[i].state != ST_DONE) continue;
                const u32 c = layer_entry(k, i, p->leaf[i].track);
                if (c != OSK_SSC_NONE) leaf_start(&p->leaf[i], c, p->gain);
            }
            if (p->palette_t >= len - k->fade_out) {
                for (u32 i = 0; i < MUS_LAYERS; i++) leaf_finish(&p->leaf[i], 0, k->fade_out);
                p->palette = 2; /* its own end, not a change of type */
                p->state = ST_FINISH;
            }
        }
        done = p->palette_t >= len;
        if (done && p->palette == 2 && !leaving) p->state = ST_PLAY; /* the next one, like after a track */
    } else {
        done = p->leaf[0].state == ST_DONE;
    }
    if (!done) return;
    if (p->state == ST_FINISH) {
        p->state = ST_DONE;
    } else if (m->flags & OSK_SSC_MUSF_PLAYS_ONE) {
        p->over = 1;
        p->state = ST_DONE;
    } else {
        type_play(p); /* the next one without a gap: pauses are in the list */
    }
}

/* ---- the list */
static Playing *find(u32 type)
{
    for (u32 i = 0; i < MUS_MAX; i++)
        if (M.p[i].used && M.p[i].type == type) return &M.p[i];
    return NULL;
}

void osk_music_add(u32 type)
{
    if (type >= M.t.type_count) return;
    Playing *p = find(type);
    if (!p) {
        for (u32 i = 0; i < MUS_MAX && !p; i++)
            if (!M.p[i].used) p = &M.p[i];
        if (!p) {
            OSK_LOGW("music: too many types wanted at once");
            return;
        }
        memset(p, 0, sizeof *p);
        p->used = 1;
        p->type = type;
        p->track = OSK_SSC_NONE;
        p->gain = p->gain_to = p->sent = 1.0f;
    }
    p->wanted = 1;
    p->over = 0;
    p->order = ++M.order;
}

void osk_music_remove(u32 type)
{
    Playing *p = find(type);
    if (!p) return;
    p->wanted = 0;
    if (p != M.cur) { /* it was playing on under another one, or never started */
        type_silence(p, ABRUPT_SECONDS);
        p->used = 0;
    }
}

int osk_music_wants(u32 type)
{
    const Playing *p = find(type);
    return p && p->wanted;
}

static Playing *top(void)
{
    Playing *b = NULL;
    for (u32 i = 0; i < MUS_MAX; i++) {
        Playing *p = &M.p[i];
        if (!p->used || !p->wanted) continue;
        const u16 a = M.t.types[p->type].priority, c = b ? M.t.types[b->type].priority : 0;
        if (!b || a < c || (a == c && p->order > b->order)) b = p;
    }
    return b;
}

void osk_music_update(f32 dt, u64 hour_bit, int dragon)
{
    if (!M.t.type_count) return;
    if (!(dt >= 0.0f)) dt = 0.0f;
    M.hb = hour_bit;
    M.dragon = dragon;
    for (u32 i = 0; i < MUS_MAX; i++)
        if (M.p[i].used) type_clock(&M.p[i], dt);

    if (M.cur && M.cur->over) { /* played its one track */
        M.cur->wanted = M.cur->over = 0;
        M.cur->state = ST_DONE;
    }
    Playing *want = top();
    if (want != M.cur) {
        const OskSscMusicType *n = want ? &M.t.types[want->type] : NULL;
        if (M.cur && n && (n->flags & OSK_SSC_MUSF_DUCKS) && M.cur->wanted) {
            gain_ramp(M.cur, duck_gain(n->ducking_cdb), DUCK_SECONDS);
        } else if (M.cur) {
            if (M.cur->state != ST_FINISH && M.cur->state != ST_DONE)
                type_finish(M.cur, n && (n->flags & OSK_SSC_MUSF_ABRUPT), M.t.types[M.cur->type].fade);
            if (M.cur->state != ST_DONE && !(n && (n->flags & (OSK_SSC_MUSF_DUCKS | OSK_SSC_MUSF_ABRUPT)))) {
                type_advance(M.cur, 1); /* still ending; the new one waits */
                return;
            }
            if (M.cur->state != ST_DONE) type_silence(M.cur, M.t.types[M.cur->type].fade > 0.0f ? DUCK_SECONDS : ABRUPT_SECONDS);
        }
        if (M.cur && !M.cur->wanted) M.cur->used = 0;
        M.cur = want;
        if (want) {
            if (want->state != ST_PLAY) {
                want->state = ST_NEW;
                want->gain = want->gain_to = want->sent = 1.0f;
            } else {
                gain_ramp(want, 1.0f, UNDUCK_SECONDS);
            }
        }
    } else if (M.cur && M.cur->state == ST_DONE) {
        M.cur->state = ST_NEW; /* it was ending and is wanted again */
    }
    if (M.cur) type_advance(M.cur, 0);
}

void osk_music_init(const OskMusicTable *t, u64 seed)
{
    memset(&M, 0, sizeof M);
    M.t = *t;
    M.rng = seed ? seed : 0x9E3779B97F4A7C15ull;
}

void osk_music_shutdown(void)
{
    for (u32 i = 0; i < MUS_MAX; i++)
        if (M.p[i].used) type_silence(&M.p[i], 0.0f); /* (nothing to do once the mixer is gone) */
    memset(&M, 0, sizeof M);
}

void osk_music_get_stats(OskMusicStats *out)
{
    memset(out, 0, sizeof *out);
    out->type = out->track = OSK_SSC_NONE;
    out->tracks_started = M.started;
    out->silences = M.silences;
    for (u32 i = 0; i < MUS_MAX; i++) out->under += M.p[i].used && &M.p[i] != M.cur && M.p[i].state == ST_PLAY;
    if (!M.cur) return;
    out->type = M.cur->type;
    out->track = M.cur->track;
    if (M.cur->palette && M.cur->state == ST_PLAY)
        for (u32 i = 0; i < MUS_LAYERS; i++)
            if (M.cur->leaf[i].voice) { out->track = M.cur->leaf[i].track; break; }
}
