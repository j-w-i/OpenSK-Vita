/* Soundscape runtime, see soundscape.h. Models: docs/audio/SOUNDSCAPE.md ([M] = engine model, not verified
 * against the PC game). */
#include "audio/soundscape.h"
#include "audio/audio_internal.h"
#include "core/log.h"
#include "core/profile.h"
#include "env/env.h"

#include <osk/collision.h>

#include <math.h>
#include <stdio.h>
#include <string.h>

#define SS_MAX_BEDS 12
#define SS_MAX_EMIT 12            /* concurrent positional emitters [M] */
#define SS_MAX_ONCE 64            /* placed one-shot sounds near by */
#define SS_EMIT_SCAN_PERIOD 0.25f /* seconds between emitter range scans */
#define SS_ROLL_PERIOD 4.0f       /* region one-shot chance is rolled once per this many seconds [M] */
#define SS_BED_FADE_IN 6.0f       /* fRegionLoopFadeInTime:Audio */
#define SS_BED_FADE_OUT 8.0f      /* fRegionLoopFadeOutTime:Audio */
#define SS_AS_FADE_IN 3.0f        /* fASFadeInTime:Audio */
#define SS_AS_FADE_OUT 8.0f       /* fASFadeOutTime:Audio */
#define SS_WATER_FADE_IN 3.0f     /* fWaterAudioFadeInSeconds:Audio */
#define SS_WATER_FADE_OUT 5.0f    /* fWaterAudioFadeOutSeconds:Audio */
#define SS_MENU_FADE_IN 0.5f      /* fMenuModeFadeInTime:Audio */
#define SS_MENU_FADE_OUT 0.5f     /* fMenuModeFadeOutTime:Audio */
#define SS_DUCK_FADE_IN 1.0f      /* fNonDialogVoiceDuckingFadeIn:Audio */
#define SS_DUCK_FADE_OUT 1.5f     /* fNonDialogVoiceDuckingFadeOut:Audio */
#define SS_FINALE_FADE_IN 3.0f    /* fMusicFinaleCrossFadeTimeIn:Audio */
#define SS_FINALE_FADE_OUT 6.0f   /* fMusicFinaleCrossFadeTimeOut:Audio */
#define SS_HARD_LAND_VEL 500.0f   /* fHardLandingDamageThreshold:Audio */
#define SS_DEFAULT_MUSIC_FADE 3.0f
#define SS_DEFAULT_REVERB_TRANS 2.0f /* fReverbTransitionTime:Audio */
#define SS_MAX_CANDIDATES 128
#define SS_MAX_WATER_PTS 16
#define SS_MUSIC_STACK_CAP 16

enum { MUS_IDLE = 0, MUS_TRACK, MUS_SILENT, MUS_GAP };

typedef struct Bed {
    u32 sound;      /* form id */
    u32 source;     /* 1 region, 2 weather */
    OskVoice voice;
    f32 volume;
    u8 keep;
    u8 positional;
} Bed;

typedef struct Emit {
    u32 ref;        /* ref form id, 0 = free */
    OskVoice voice;
    f32 retrigger;  /* seconds until a loop that could not start is tried again */
    u8 keep;
    u8 looping;
} Emit;

typedef struct Cand {
    const OskSscEmitter *e;
    const OskSoundDesc *d;
    f32 dist2;
} Cand;

static struct {
    int enabled, tried;
    const u8 *table;
    void *owned; /* table copy in the audio heap */
    const OskSscHeader *h;
    const OskSscMusicType *types;
    u32 type_count;
    const OskSscTrack *tracks;
    u32 track_count;
    const u32 *refs;
    u32 ref_count;
    const OskSscRegion *regions;
    u32 region_count;
    const OskSscRegionSound *rsounds;
    u32 rsound_count;
    const OskSscWeatherSound *wsounds;
    u32 wsound_count;
    const OskSscCell *cells;
    u32 cell_count;
    const OskSscEmitter *emitters;
    u32 emitter_count;
    const OskSscFootstep *steps;
    u32 step_count;
    /* Optional OSX1 extended sections (NULL/0 on legacy v1 paks) */
    const OskSscReverb *reverbs;
    u32 reverb_count;
    const OskSscAcousticSpace *aspc;
    u32 aspc_count;
    const OskSscCellAcoustic *cell_acoustics;
    u32 cell_acoustic_count;
    const OskSscWaterSound *water_sounds;
    u32 water_sound_count;
    const OskSscTrackLoop *track_loops;
    u32 track_loop_count;
    const OskSscSoundCategory *snct;
    u32 snct_count;
    const OskSscSoundOutput *sopm;
    u32 sopm_count;
    const OskSscSndrLink *sndr_links;
    u32 sndr_link_count;
    /* Acoustic space & water proximity runtime state */
    u32 active_aspc_idx;     /* OSK_SSC_NONE if none */
    u32 override_aspc_form;  /* 0 = follow cell */
    u32 last_revb_idx;       /* OSK_SSC_NONE = none/legacy */
    u32 cached_ac_cell;      /* cached cell form_id for find_cell_acoustic */
    u32 cached_ac_aspc_idx;  /* cached acoustic space index (OSK_SSC_NONE if none) */
    f32 reverb_trans_sec;
    u8 combat_music_override;
    OskWaterAudioPoint water_pts[SS_MAX_WATER_PTS];
    u32 water_pt_count;
    f32 water_amb_fade;
    u32 water_last_form;     /* water heard last: the bed fades out there once the player is out of range */
    f32 water_last_pos[3];

    u64 rng;
    /* music */
    u32 mus_type;        /* index, OSK_SSC_NONE */
    u32 mus_track;       /* index of the playing track (single or silent), OSK_SSC_NONE */
    u32 mus_last;        /* last chosen entry of the type list (track index) */
    u32 mus_order_pos;
    u32 mus_palette;     /* palette being played, OSK_SSC_NONE */
    u32 mus_palette_pos;
    f32 mus_palette_time;
    int mus_state;
    f32 mus_timer;
    u32 mus_played;      /* tracks played in the current type */
    f32 mus_fade_next;   /* fade-in for the next track */
    f32 mus_fade_out_next; /* fade-out for the outgoing track (asymmetric finale crossfade) */
    /* ambience */
    Bed beds[SS_MAX_BEDS];
    f32 roll_timer;
    f32 thunder_timer;
    u32 attached_interior;
    /* emitters */
    Emit emit[SS_MAX_EMIT];
    struct { u32 ref; u8 here, heard; } once[SS_MAX_ONCE]; /* the placed one-shots that are there and switched on */
    f32 scan_timer;
    /* footsteps */
    f32 step_dist;
    f32 log_timer;
    u8 step_foot, was_grounded;
    int last_interior;
    /* Skyrim LE smooth audio state ramps */
    f32 reverb_fade, reverb_sent;
    f32 water_fade, menu_fade, duck_fade;
    OskSoundscapeStats st;
} S;

/* ------------------------------------------------------------------ helpers */
static f32 rnd(void)
{
    S.rng ^= S.rng << 13;
    S.rng ^= S.rng >> 7;
    S.rng ^= S.rng << 17;
    return (f32)(S.rng >> 40) * (1.0f / 16777216.0f);
}

static int sec_ok(const OskSscHeader *h, u32 size, u32 sec, u32 elem)
{
    return (u64)h->sec[sec].offset + (u64)h->sec[sec].count * elem <= size && (h->sec[sec].offset & 3u) == 0;
}

int osk_soundscape_table_valid(const void *table, u32 size)
{
    const OskSscHeader *h = (const OskSscHeader *)table;
    if (!table || size < sizeof *h || ((uintptr_t)table & 7u) || h->magic != OSK_SSC_MAGIC ||
        h->version != OSK_SSC_VERSION || h->header_size != sizeof *h)
        return 0;
    static const u32 elem[OSK_SSC_SEC_COUNT] = {
        sizeof(OskSscMusicType), sizeof(OskSscTrack),    sizeof(u32),           sizeof(OskSscRegion),
        sizeof(OskSscRegionSound), sizeof(OskSscWeatherSound), sizeof(OskSscCell), sizeof(OskSscEmitter),
        sizeof(OskSscFootstep)};
    for (u32 i = 0; i < OSK_SSC_SEC_COUNT; i++)
        if (!sec_ok(h, size, i, elem[i]))
            return 0;
    /* cross references */
    const u32 nref = h->sec[OSK_SSC_SEC_REFS].count, ntrk = h->sec[OSK_SSC_SEC_TRACKS].count;
    const u32 *refs = (const u32 *)osk_ssc_section(table, OSK_SSC_SEC_REFS, NULL);
    const OskSscMusicType *mt = (const OskSscMusicType *)osk_ssc_section(table, OSK_SSC_SEC_MUSIC_TYPES, NULL);
    for (u32 i = 0; i < h->sec[OSK_SSC_SEC_MUSIC_TYPES].count; i++)
        if ((u64)mt[i].first_track + mt[i].track_count > nref)
            return 0;
    const OskSscTrack *tr = (const OskSscTrack *)osk_ssc_section(table, OSK_SSC_SEC_TRACKS, NULL);
    for (u32 i = 0; i < ntrk; i++)
        if ((u64)tr[i].first_child + tr[i].child_count > nref)
            return 0;
    for (u32 i = 0; i < nref; i++) (void)refs[i]; /* refs are range-checked at use */
    const OskSscCell *c = (const OskSscCell *)osk_ssc_section(table, OSK_SSC_SEC_CELLS, NULL);
    for (u32 i = 0; i < h->sec[OSK_SSC_SEC_CELLS].count; i++)
        if ((u64)c[i].first_region + c[i].region_count > nref ||
            (u64)c[i].first_emitter + c[i].emitter_count > h->sec[OSK_SSC_SEC_EMITTERS].count)
            return 0;
    const OskSscRegion *g = (const OskSscRegion *)osk_ssc_section(table, OSK_SSC_SEC_REGIONS, NULL);
    for (u32 i = 0; i < h->sec[OSK_SSC_SEC_REGIONS].count; i++)
        if ((u64)g[i].first_sound + g[i].sound_count > h->sec[OSK_SSC_SEC_REGION_SOUNDS].count)
            return 0;
    /* Optional backwards-compatible OSX1 extension block */
    if (h->reserved[1] == OSK_SSC_EXT_MAGIC) {
        const OskSscExtHeader *eh = osk_ssc_ext_header(table, size);
        if (!eh)
            return 0;
        static const u32 ext_elem[OSK_SSC_EXT_COUNT] = {
            sizeof(OskSscReverb),       sizeof(OskSscAcousticSpace), sizeof(OskSscCellAcoustic),
            sizeof(OskSscWaterSound),   sizeof(OskSscTrackLoop),     sizeof(OskSscSoundCategory),
            sizeof(OskSscSoundOutput),  sizeof(OskSscSndrLink)
        };
        for (u32 i = 0; i < OSK_SSC_EXT_COUNT; i++) {
            if ((eh->sec[i].offset & 3u) != 0 ||
                (u64)eh->sec[i].offset + (u64)eh->sec[i].count * ext_elem[i] > size)
                return 0;
        }
    }
    return 1;
}

static void reset_state(void)
{
    S.mus_type = S.mus_track = S.mus_last = S.mus_palette = OSK_SSC_NONE;
    S.mus_state = MUS_IDLE;
    S.mus_order_pos = 0;
    S.mus_played = 0;
    S.cached_ac_cell = 0;
    S.cached_ac_aspc_idx = OSK_SSC_NONE;
    memset(S.beds, 0, sizeof S.beds);
    memset(S.emit, 0, sizeof S.emit);
    memset(S.once, 0, sizeof S.once);
    S.roll_timer = SS_ROLL_PERIOD * 0.5f;
    S.mus_fade_next = SS_DEFAULT_MUSIC_FADE;
    S.mus_fade_out_next = SS_DEFAULT_MUSIC_FADE;
    S.reverb_fade = 0.0f;
    S.reverb_sent = -1.0f;
    S.water_fade = S.menu_fade = S.duck_fade = 0.0f;
    S.active_aspc_idx = OSK_SSC_NONE;
    S.last_revb_idx = OSK_SSC_NONE;
    S.reverb_trans_sec = SS_DEFAULT_REVERB_TRANS;
    S.water_amb_fade = 0.0f;
}

OskResult osk_soundscape_init_table(const void *table, u32 size)
{
    if (!osk_soundscape_table_valid(table, size)) {
        OSK_LOGE("soundscape: invalid OSSC table (%u bytes)", (unsigned)size);
        return OSK_ERR_FORMAT;
    }
    S.table = (const u8 *)table;
    S.h = (const OskSscHeader *)table;
    S.types = (const OskSscMusicType *)osk_ssc_section(table, OSK_SSC_SEC_MUSIC_TYPES, &S.type_count);
    S.tracks = (const OskSscTrack *)osk_ssc_section(table, OSK_SSC_SEC_TRACKS, &S.track_count);
    S.refs = (const u32 *)osk_ssc_section(table, OSK_SSC_SEC_REFS, &S.ref_count);
    S.regions = (const OskSscRegion *)osk_ssc_section(table, OSK_SSC_SEC_REGIONS, &S.region_count);
    S.rsounds = (const OskSscRegionSound *)osk_ssc_section(table, OSK_SSC_SEC_REGION_SOUNDS, &S.rsound_count);
    S.wsounds = (const OskSscWeatherSound *)osk_ssc_section(table, OSK_SSC_SEC_WEATHER_SOUNDS, &S.wsound_count);
    S.cells = (const OskSscCell *)osk_ssc_section(table, OSK_SSC_SEC_CELLS, &S.cell_count);
    S.emitters = (const OskSscEmitter *)osk_ssc_section(table, OSK_SSC_SEC_EMITTERS, &S.emitter_count);
    S.steps = (const OskSscFootstep *)osk_ssc_section(table, OSK_SSC_SEC_FOOTSTEPS, &S.step_count);
    /* Optional OSX1 extension tables */
    S.reverbs = (const OskSscReverb *)osk_ssc_ext_section(table, size, OSK_SSC_EXT_REVERBS, &S.reverb_count);
    S.aspc = (const OskSscAcousticSpace *)osk_ssc_ext_section(table, size, OSK_SSC_EXT_ACOUSTIC_SPACES, &S.aspc_count);
    S.cell_acoustics = (const OskSscCellAcoustic *)osk_ssc_ext_section(table, size, OSK_SSC_EXT_CELL_ACOUSTICS, &S.cell_acoustic_count);
    S.water_sounds = (const OskSscWaterSound *)osk_ssc_ext_section(table, size, OSK_SSC_EXT_WATER_SOUNDS, &S.water_sound_count);
    S.track_loops = (const OskSscTrackLoop *)osk_ssc_ext_section(table, size, OSK_SSC_EXT_TRACK_LOOPS, &S.track_loop_count);
    S.snct = (const OskSscSoundCategory *)osk_ssc_ext_section(table, size, OSK_SSC_EXT_SNCT, &S.snct_count);
    S.sopm = (const OskSscSoundOutput *)osk_ssc_ext_section(table, size, OSK_SSC_EXT_SOPM, &S.sopm_count);
    S.sndr_links = (const OskSscSndrLink *)osk_ssc_ext_section(table, size, OSK_SSC_EXT_SNDR_LINKS, &S.sndr_link_count);
    if (osk_audio_state) {
        osk_audio_set_snct_tree(S.snct, S.snct_count);
        osk_audio_set_sndr_links(S.sndr_links, S.sndr_link_count, S.sopm, S.sopm_count);
    }
    if (!S.rng)
        S.rng = 0x9E3779B97F4A7C15ull;
    reset_state();
    S.enabled = S.tried = 1;
    S.st.enabled = 1;
    OSK_LOGI("soundscape: %u music types, %u tracks, %u regions, %u cells, %u emitters, %u footstep rows",
             (unsigned)S.type_count, (unsigned)S.track_count, (unsigned)S.region_count, (unsigned)S.cell_count,
             (unsigned)S.emitter_count, (unsigned)S.step_count);
    return OSK_OK;
}

static void init_from_pak(const char *root)
{
    S.tried = 1;
    char path[512];
    snprintf(path, sizeof path, "%s%s", root ? root : "", "soundscape.osk");
    if (osk_audio_mount(path) != OSK_OK) {
        OSK_LOGW("soundscape: %s missing, soundscape disabled", path);
        return;
    }
    u32 size = 0;
    void *blob = osk_audio_load_blob(OSK_SSC_KEY, &size);
    if (!blob) {
        OSK_LOGW("soundscape: no OSSC table in %s", path);
        return;
    }
    if (osk_soundscape_init_table(blob, size) != OSK_OK) {
        osk_audio_free_blob(blob);
        return;
    }
    S.owned = blob;
}

void osk_soundscape_preload(const char *data_root)
{
    if (osk_audio_state && !S.tried)
        init_from_pak(data_root);
}

void osk_soundscape_shutdown(void)
{
    if (S.enabled) {
        osk_audio_music_stop(0.0f);
        for (u32 i = 0; i < SS_MAX_BEDS; i++)
            osk_audio_stop(S.beds[i].voice, 0.0f);
        for (u32 i = 0; i < SS_MAX_EMIT; i++)
            osk_audio_stop(S.emit[i].voice, 0.0f);
        if (osk_audio_state) {
            osk_audio_set_reverb(NULL);
            osk_audio_set_underwater(0.0f);
            osk_audio_set_snct_tree(NULL, 0);
            osk_audio_set_sndr_links(NULL, 0, NULL, 0);
            for (u32 c = 0; c < OSK_SCAT_COUNT; c++)
                osk_audio_set_category_duck(c, 1.0f);
        }
    }
    if (S.owned)
        osk_audio_free_blob(S.owned);
    memset(&S, 0, sizeof S);
}

void osk_soundscape_get_stats(OskSoundscapeStats *out)
{
    *out = S.st;
    out->enabled = S.enabled;
    out->music_type = S.mus_type < S.type_count ? S.types[S.mus_type].name : "";
    out->music_track = S.mus_track < S.track_count ? S.tracks[S.mus_track].name : "";
    out->reverb_fade = S.reverb_fade;
    out->water_fade = S.water_fade;
    out->menu_fade = S.menu_fade;
    out->duck_fade = S.duck_fade;
}

void osk_soundscape_on_cell_attached(u32 cell_form_id) { S.attached_interior = cell_form_id; }
void osk_soundscape_on_cell_detached(u32 cell_form_id)
{
    if (S.attached_interior == cell_form_id)
        S.attached_interior = 0;
}

u32 osk_soundscape_colshape_material(const void *part, u32 part_size, u32 tri)
{
    const u8 *p = (const u8 *)part;
    if (!p || part_size < 56)
        return 0;
    u32 tri_count, ext;
    memcpy(&tri_count, p + 8, 4);
    memcpy(&ext, p + 52, 4); /* OskColShape.ext_offset */
    if (!ext || (u64)ext + sizeof(OskColShapeExt) > part_size || tri >= tri_count)
        return 0;
    OskColShapeExt x;
    memcpy(&x, p + ext, sizeof x);
    if (x.magic != OSK_FOURCC('O', 'S', 'K', 'X') || (u64)x.tri_material_offset + tri_count > part_size ||
        (u64)x.material_offset + 4u * x.material_count > part_size)
        return 0;
    u8 m = p[x.tri_material_offset + tri];
    if (m >= x.material_count)
        return 0;
    u32 crc;
    memcpy(&crc, p + x.material_offset + 4u * m, 4);
    return crc;
}

/* ------------------------------------------------------------------ lookups */
static const OskSscCell *find_ext_cell(u32 world, s32 gx, s32 gy)
{
    u32 lo = 0, hi = S.cell_count;
    while (lo < hi) {
        u32 mid = lo + (hi - lo) / 2;
        const OskSscCell *c = &S.cells[mid];
        int less = c->world != world ? c->world < world : c->grid_y != gy ? c->grid_y < gy : c->grid_x < gx;
        if (less)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (lo < S.cell_count && S.cells[lo].world == world && S.cells[lo].grid_x == gx && S.cells[lo].grid_y == gy)
        return &S.cells[lo];
    return NULL;
}

static const OskSscCell *find_int_cell(u32 form)
{
    /* interiors are the world == 0 prefix, sorted by (0, 0, 0, form id) = by form id */
    u32 lo = 0, hi = S.cell_count;
    while (lo < hi) {
        u32 mid = lo + (hi - lo) / 2;
        if (S.cells[mid].world == 0 && S.cells[mid].form_id < form)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo < S.cell_count && S.cells[lo].world == 0 && S.cells[lo].form_id == form ? &S.cells[lo] : NULL;
}

u32 osk_soundscape_cell_location(u32 world, s32 gx, s32 gy, u32 interior_cell)
{
    if (!S.cells || !S.cell_count)
        return 0;
    const OskSscCell *c = interior_cell ? find_int_cell(interior_cell) : find_ext_cell(world, gx, gy);
    return c ? c->location : 0;
}

static u32 ref_at(u32 i) { return i < S.ref_count ? S.refs[i] : OSK_SSC_NONE; }

int osk_soundscape_in_region(u32 region, u32 world, s32 gx, s32 gy)
{
    const OskSscCell *c = S.cells && S.cell_count && world ? find_ext_cell(world, gx, gy) : NULL;
    for (u32 i = 0; c && i < c->region_count; i++) {
        const u32 g = ref_at(c->first_region + i);
        if (g < S.region_count && S.regions[g].form_id == region)
            return 1;
    }
    return 0;
}

static u64 hour_bit(f32 hour)
{
    hour = fmodf(hour, 24.0f);
    if (hour < 0.0f)
        hour += 24.0f;
    return osk_ssc_hour_bit(hour);
}

/* ------------------------------------------------------------------ music */
static int track_usable(u32 t, u64 hb, int depth)
{
    if (t >= S.track_count || depth > 3)
        return 0;
    const OskSscTrack *k = &S.tracks[t];
    if (!(k->hour_mask & hb))
        return 0;
    if (k->type == OSK_SSC_TRK_SINGLE)
        return k->key && !(k->flags & OSK_SSC_TRK_MISSING);
    if (k->type == OSK_SSC_TRK_SILENT)
        return 1;
    for (u32 i = 0; i < k->child_count; i++) {
        u32 c = ref_at(k->first_child + i);
        if (c < S.track_count && S.tracks[c].type == OSK_SSC_TRK_SINGLE && track_usable(c, hb, depth + 1))
            return 1;
    }
    return 0;
}

static f32 type_fade(u32 type)
{
    if (type >= S.type_count)
        return SS_DEFAULT_MUSIC_FADE;
    const OskSscMusicType *m = &S.types[type];
    if (m->flags & OSK_SSC_MUSF_ABRUPT)
        return 0.5f;
    return m->fade > 0.0f ? m->fade : SS_DEFAULT_MUSIC_FADE;
}

static const OskSscTrackLoop *find_track_loop(u32 track_idx)
{
    if (!S.track_loops || !S.track_loop_count)
        return NULL;
    u32 lo = 0, hi = S.track_loop_count;
    while (lo < hi) {
        u32 mid = lo + (hi - lo) / 2;
        if (S.track_loops[mid].track_index < track_idx)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo < S.track_loop_count && S.track_loops[lo].track_index == track_idx ? &S.track_loops[lo] : NULL;
}

static const OskSscCellAcoustic *find_cell_acoustic(u32 cell_form_id)
{
    if (!S.cell_acoustics || !S.cell_acoustic_count || !cell_form_id)
        return NULL;
    u32 lo = 0, hi = S.cell_acoustic_count;
    while (lo < hi) {
        u32 mid = lo + (hi - lo) / 2;
        if (S.cell_acoustics[mid].cell_form_id < cell_form_id)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo < S.cell_acoustic_count && S.cell_acoustics[lo].cell_form_id == cell_form_id ? &S.cell_acoustics[lo] : NULL;
}

static u32 find_aspc_index(u32 form_id)
{
    if (!S.aspc || !S.aspc_count || !form_id)
        return OSK_SSC_NONE;
    u32 lo = 0, hi = S.aspc_count;
    while (lo < hi) {
        u32 mid = lo + (hi - lo) / 2;
        if (S.aspc[mid].form_id < form_id)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo < S.aspc_count && S.aspc[lo].form_id == form_id ? lo : OSK_SSC_NONE;
}

static u32 find_water_sound(u32 water_form_id)
{
    if (!S.water_sounds || !S.water_sound_count)
        return 0;
    if (water_form_id) {
        u32 lo = 0, hi = S.water_sound_count;
        while (lo < hi) {
            u32 mid = lo + (hi - lo) / 2;
            if (S.water_sounds[mid].water_form_id < water_form_id)
                lo = mid + 1;
            else
                hi = mid;
        }
        if (lo < S.water_sound_count && S.water_sounds[lo].water_form_id == water_form_id)
            return S.water_sounds[lo].ambient_sound;
    }
    return S.water_sounds[0].ambient_sound;
}

/* Starts one leaf track (single or silent). Returns 1 if something started. */
static int start_leaf(u32 t, f32 fade_in, f32 fade_out)
{
    const OskSscTrack *k = &S.tracks[t];
    if (k->type == OSK_SSC_TRK_SILENT) {
        osk_audio_music_stop(fade_out);
        S.mus_state = MUS_SILENT;
        S.mus_timer = k->duration > 0.0f ? k->duration : 10.0f;
        S.mus_track = t;
        S.st.music_silences++;
        return 1;
    }
    const OskSscTrackLoop *lp = find_track_loop(t);
    OskVoice mv;
    if (lp && lp->loop_end_sec > lp->loop_begin_sec)
        mv = osk_audio_music_play_looped(k->key, fade_in, fade_out, lp->loop_begin_sec, lp->loop_end_sec, lp->loop_count);
    else
        mv = osk_audio_music_play_ex(k->key, fade_in, fade_out, 0);
    if (!mv)
        return 0;
    S.mus_state = MUS_TRACK;
    S.mus_track = t;
    S.mus_timer = 0.0f;
    S.st.music_tracks_started++;
    OSK_LOGI("soundscape: music %s / %s", S.mus_type < S.type_count ? S.types[S.mus_type].name : "-", k->name);
    return 1;
}

/* Next child of the current palette, or 0 when the palette is done. */
static int palette_step(u64 hb, f32 fade_in, f32 fade_out)
{
    const OskSscTrack *p = &S.tracks[S.mus_palette];
    if (p->duration > 0.0f && S.mus_palette_time >= p->duration)
        return 0;
    while (S.mus_palette_pos < p->child_count) {
        u32 c = ref_at(p->first_child + S.mus_palette_pos++);
        if (c < S.track_count && S.tracks[c].type != OSK_SSC_TRK_PALETTE && track_usable(c, hb, 1) &&
            start_leaf(c, fade_in, fade_out))
            return 1;
    }
    return 0;
}

/* Skyrim-style selection [M, from the MUSC flags]: cycle types pick a random usable entry (never the same
 * one twice in a row) or the next one in order with "maintain track order"; types without "cycle" play one
 * entry, then a 20..60 s gap, then another. */
static void next_in_type(u64 hb)
{
    S.mus_palette = OSK_SSC_NONE;
    if (S.mus_type >= S.type_count) {
        osk_audio_music_stop(S.mus_fade_out_next > 0.0f ? S.mus_fade_out_next : SS_DEFAULT_MUSIC_FADE);
        S.mus_state = MUS_IDLE;
        S.mus_track = OSK_SSC_NONE;
        return;
    }
    const OskSscMusicType *m = &S.types[S.mus_type];
    if (m->kind == OSK_SSC_MUS_SILENT || m->track_count == 0) {
        osk_audio_music_stop(S.mus_fade_out_next > 0.0f ? S.mus_fade_out_next : type_fade(S.mus_type));
        S.mus_state = MUS_IDLE;
        S.mus_track = OSK_SSC_NONE;
        return;
    }
    if (!(m->flags & OSK_SSC_MUSF_CYCLE) && S.mus_played > 0 && S.mus_state != MUS_GAP) {
        S.mus_state = MUS_GAP;
        S.mus_timer = 20.0f + 40.0f * rnd();
        S.mus_track = OSK_SSC_NONE;
        return;
    }
    u32 cand[SS_MAX_CANDIDATES], n = 0;
    u32 pick = OSK_SSC_NONE;
    if (m->flags & OSK_SSC_MUSF_KEEP_ORDER) {
        for (u32 i = 0; i < m->track_count && pick == OSK_SSC_NONE; i++) {
            u32 t = ref_at(m->first_track + (S.mus_order_pos + i) % m->track_count);
            if (track_usable(t, hb, 0)) {
                pick = t;
                S.mus_order_pos = (S.mus_order_pos + i + 1) % m->track_count;
            }
        }
    } else {
        for (u32 i = 0; i < m->track_count && n < SS_MAX_CANDIDATES; i++) {
            u32 t = ref_at(m->first_track + i);
            if (track_usable(t, hb, 0))
                cand[n++] = t;
        }
        if (n > 1) { /* avoid an immediate repeat */
            u32 w = 0;
            for (u32 i = 0; i < n; i++)
                if (cand[i] != S.mus_last)
                    cand[w++] = cand[i];
            if (w)
                n = w;
        }
        if (n)
            pick = cand[(u32)(rnd() * (f32)n) % n];
    }
    if (pick == OSK_SSC_NONE) { /* nothing usable now (e.g. time window): retry shortly */
        S.mus_state = MUS_GAP;
        S.mus_timer = 15.0f;
        S.mus_track = OSK_SSC_NONE;
        return;
    }
    S.mus_last = pick;
    S.mus_played++;
    const f32 fade_in = S.mus_fade_next;
    const f32 fade_out = S.mus_fade_out_next > 0.0f ? S.mus_fade_out_next : fade_in;
    S.mus_fade_next = 1.0f;
    S.mus_fade_out_next = 1.0f;
    if (S.tracks[pick].type == OSK_SSC_TRK_PALETTE) {
        S.mus_palette = pick;
        S.mus_palette_pos = 0;
        S.mus_palette_time = 0.0f;
        if (palette_step(hb, fade_in, fade_out))
            return;
        S.mus_palette = OSK_SSC_NONE;
    } else if (start_leaf(pick, fade_in, fade_out)) {
        return;
    }
    S.mus_state = MUS_GAP; /* stream refused (all stream slots busy): retry soon */
    S.mus_timer = 2.0f;
}

static int type_has_silence(u32 type)
{
    if (type >= S.type_count)
        return 1;
    const OskSscMusicType *m = &S.types[type];
    for (u32 i = 0; i < m->track_count; i++) {
        u32 t = ref_at(m->first_track + i);
        if (t < S.track_count && S.tracks[t].type != OSK_SSC_TRK_SINGLE)
            return 1; /* silent tracks or palettes (which carry their own silences) */
    }
    return 0;
}

static u32 place_music(const OskSoundscapeInput *in, const OskSscCell *cell)
{
    if (cell && cell->music_type < S.type_count)
        return cell->music_type;
    if (cell) { /* highest-priority region with music */
        u32 best = OSK_SSC_NONE;
        int best_pri = -1;
        for (u32 i = 0; i < cell->region_count; i++) {
            u32 g = ref_at(cell->first_region + i);
            if (g < S.region_count && S.regions[g].music_type < S.type_count && (int)S.regions[g].priority > best_pri) {
                best = S.regions[g].music_type;
                best_pri = S.regions[g].priority;
            }
        }
        if (best != OSK_SSC_NONE)
            return best;
    }
    if (in->world_form_id && S.h->world_music_type[0] == in->world_form_id)
        return S.h->world_music_type[1];
    return OSK_SSC_NONE;
}

static struct { u32 form[SS_MUSIC_STACK_CAP]; u32 n; } s_added; /* MUSC priority stack, oldest first */
void osk_soundscape_music(u32 form, int add)
{
    if (!form) { s_added.n = 0; return; }
    for (u32 i = 0; i < s_added.n; i++)
        if (s_added.form[i] == form) {
            memmove(s_added.form + i, s_added.form + i + 1, (--s_added.n - i) * sizeof s_added.form[0]);
            break;
        }
    if (add && form) {
        if (s_added.n == SS_MUSIC_STACK_CAP)
            memmove(s_added.form, s_added.form + 1, (--s_added.n) * sizeof s_added.form[0]);
        s_added.form[s_added.n++] = form;
    }
}
void osk_soundscape_music_push(u32 form) { osk_soundscape_music(form, 1); }
void osk_soundscape_music_pop(u32 form) { osk_soundscape_music(form, 0); }
void osk_soundscape_set_combat_music(u8 combat_music_kind) { S.combat_music_override = combat_music_kind; }
void osk_soundscape_set_acoustic_space(u32 aspc_form_id) { S.override_aspc_form = aspc_form_id; }
void osk_soundscape_set_reverb_transition_time(f32 seconds)
{
    S.reverb_trans_sec = seconds < 0.0f ? 0.0f : (seconds > 30.0f ? 30.0f : seconds);
    osk_audio_set_reverb_transition_time(S.reverb_trans_sec);
}
void osk_soundscape_set_water_points(const OskWaterAudioPoint *pts, u32 count)
{
    if (!pts || !count) { S.water_pt_count = 0; return; }
    if (count > SS_MAX_WATER_PTS) count = SS_MAX_WATER_PTS;
    memcpy(S.water_pts, pts, count * sizeof *pts);
    S.water_pt_count = count;
}

static u32 find_music_by_name(const char *edid)
{
    for (u32 i = 0; i < S.type_count; i++)
        if (strcmp(S.types[i].name, edid) == 0)
            return i;
    return OSK_SSC_NONE;
}

static u32 find_music_by_form(u32 form_id)
{
    u32 lo = 0, hi = S.type_count;
    while (lo < hi) {
        u32 mid = lo + (hi - lo) / 2;
        if (S.types[mid].form_id < form_id) lo = mid + 1;
        else hi = mid;
    }
    return lo < S.type_count && S.types[lo].form_id == form_id ? lo : OSK_SSC_NONE;
}

static u32 combat_music_type(const OskSoundscapeInput *in)
{
    u8 kind = in->combat_music_kind ? in->combat_music_kind : S.combat_music_override;
    if (!kind && !in->in_combat)
        return OSK_SSC_NONE;
    if (!kind && in->in_combat)
        kind = OSK_COMBAT_MUS_NORMAL;
    u32 idx = OSK_SSC_NONE;
    switch (kind) {
    case OSK_COMBAT_MUS_DRAGON:
        idx = find_music_by_name("MUSCombatDragon");
        if (idx == OSK_SSC_NONE) idx = find_music_by_name("MUSCombatBossChargen");
        if (idx == OSK_SSC_NONE) idx = find_music_by_name("MUSCombatBoss");
        break;
    case OSK_COMBAT_MUS_BOSS:
        idx = find_music_by_name("MUSCombatBoss");
        break;
    case OSK_COMBAT_MUS_CIVILWAR:
        idx = find_music_by_name("MUSCombatCivilWar");
        break;
    case OSK_COMBAT_MUS_NORMAL:
    default:
        idx = find_music_by_name("MUSCombat");
        break;
    }
    if (idx == OSK_SSC_NONE) idx = find_music_by_name("MUSCombat");
    if (idx == OSK_SSC_NONE) {
        for (u32 i = 0; i < S.type_count; i++)
            if (S.types[i].kind == OSK_SSC_MUS_COMBAT) { idx = i; break; }
    }
    return idx;
}

/* Full Skyrim LE MUSC priority stack: place music (base) + combat music + script-pushed MUSC stack.
 * Lower MUSC.priority wins; ties are broken by stack recency (most recently pushed wins). */
static u32 desired_music(const OskSoundscapeInput *in, const OskSscCell *cell)
{
    u32 best = place_music(in, cell);
    int best_pri = best < S.type_count ? (int)S.types[best].priority : (1 << 30);

    const u32 cidx = combat_music_type(in);
    if (cidx < S.type_count && (int)S.types[cidx].priority <= best_pri) {
        best = cidx;
        best_pri = (int)S.types[cidx].priority;
    }
    /* Script stack evaluated oldest -> newest so newer entries break ties via <= */
    for (u32 k = 0; k < s_added.n; k++) {
        u32 idx = find_music_by_form(s_added.form[k]);
        if (idx < S.type_count && (int)S.types[idx].priority <= best_pri) {
            best = idx;
            best_pri = (int)S.types[idx].priority;
        }
    }
    return best;
}

static void music_update(const OskSoundscapeInput *in, const OskSscCell *cell, u64 hb)
{
    const u32 want = desired_music(in, cell);
    if (want != S.mus_type) {
        const int leaving_combat = S.mus_type < S.type_count && S.types[S.mus_type].kind == OSK_SSC_MUS_COMBAT;
        S.mus_type = want;
        S.mus_played = 0;
        S.mus_order_pos = 0;
        S.mus_last = OSK_SSC_NONE;
        if (leaving_combat) {
            /* Skyrim music finale asymmetric crossfade (3.0s in / 6.0s out) */
            S.mus_fade_next = SS_FINALE_FADE_IN;
            S.mus_fade_out_next = SS_FINALE_FADE_OUT;
        } else {
            S.mus_fade_next = type_fade(want);
            S.mus_fade_out_next = S.mus_fade_next;
        }
        S.mus_state = MUS_IDLE;
        S.mus_palette = OSK_SSC_NONE;
        next_in_type(hb); /* crossfades from the old track (osk_audio_music_play_ex) or fades it out */
        return;
    }
    if (S.mus_palette != OSK_SSC_NONE)
        S.mus_palette_time += in->dt;
    int done = 0;
    switch (S.mus_state) {
    case MUS_IDLE: done = S.mus_type != OSK_SSC_NONE; break;
    case MUS_TRACK: done = !osk_audio_is_playing(osk_audio_state ? osk_audio_state->music : 0); break;
    case MUS_SILENT:
    case MUS_GAP:
        S.mus_timer -= in->dt;
        done = S.mus_timer <= 0.0f;
        break;
    }
    if (!done)
        return;
    if (S.mus_palette != OSK_SSC_NONE && palette_step(hb, 1.0f, 1.0f))
        return;
    if (S.mus_state == MUS_TRACK && S.mus_type < S.type_count && (S.types[S.mus_type].flags & OSK_SSC_MUSF_PLAYS_ONE)) {
        const u32 before = s_added.n; /* a script's piece that plays once has played: the place's own again */
        osk_soundscape_music(S.types[S.mus_type].form_id, 0);
        if (s_added.n != before) return;
    }
    if (S.mus_state == MUS_TRACK && !type_has_silence(S.mus_type)) {
        /* [M] types whose list has no silent track (town, tavern) still breathe between tracks */
        S.mus_state = MUS_GAP;
        S.mus_timer = 10.0f + 20.0f * rnd();
        S.mus_track = OSK_SSC_NONE;
        S.st.music_silences++;
        return;
    }
    next_in_type(hb);
}

/* ------------------------------------------------------------------ ambience */
static Bed *bed_find(u32 sound, u32 source)
{
    for (u32 i = 0; i < SS_MAX_BEDS; i++)
        if (S.beds[i].voice && S.beds[i].sound == sound && S.beds[i].source == source)
            return &S.beds[i];
    return NULL;
}

static void bed_want(u32 sound, u32 source, f32 volume, const f32 listener[3])
{
    if (!(volume > 0.01f)) /* a NaN too: kept, it would never compare as a change and the bed stayed silent */
        return;
    Bed *b = bed_find(sound, source);
    if (b) {
        b->keep = 1;
        if (fabsf(b->volume - volume) > 0.02f) {
            osk_audio_set_volume(b->voice, volume);
            b->volume = volume;
        }
        if (b->positional)
            osk_audio_set_position(b->voice, listener);
        return;
    }
    const OskSoundDesc *d = osk_audio_find_desc(sound);
    if (!d)
        return;
    for (u32 i = 0; i < SS_MAX_BEDS; i++) {
        if (S.beds[i].voice)
            continue;
        OskVoice v = osk_audio_play_desc_ex(d, (d->flags & OSK_SDESC_3D) ? listener : NULL, volume, SS_BED_FADE_IN);
        if (!v)
            return;
        S.beds[i] = (Bed){.sound = sound, .source = source, .voice = v, .volume = volume, .keep = 1,
                          .positional = (d->flags & OSK_SDESC_3D) != 0};
        return;
    }
}

static void oneshot(u32 sound, const f32 listener[3])
{
    const OskSoundDesc *d = osk_audio_find_desc(sound);
    if (!d || (d->flags & OSK_SDESC_LOOP))
        return;
    f32 pos[3];
    const f32 a = rnd() * 6.2831853f, r = 600.0f + 1200.0f * rnd(); /* [M] around the listener */
    pos[0] = listener[0] + cosf(a) * r;
    pos[1] = listener[1] + sinf(a) * r;
    pos[2] = listener[2] + 300.0f * rnd();
    if (osk_audio_play_desc(d, pos, 1.0f))
        S.st.oneshots_played++;
}

static void ambience_update(const OskSoundscapeInput *in, const OskSscCell *cell, u64 hb)
{
    const OskEnvState *env = in->env;
    const f32 *lp = in->listener->pos;
    u32 wflags = env ? (env->weather_flags & 0xFu) : OSK_SSC_RS_PLEASANT;
    if (!wflags)
        wflags = OSK_SSC_RS_PLEASANT;
    for (u32 i = 0; i < SS_MAX_BEDS; i++)
        S.beds[i].keep = 0;

    S.roll_timer -= in->dt;
    const int roll = S.roll_timer <= 0.0f;
    if (roll)
        S.roll_timer += SS_ROLL_PERIOD;
    S.st.region_count = 0;
    const int interior = in->world_form_id == 0;
    /* ASPC ambient loop & region sound override (when present in OSX1 extension). */
    u32 aspc_region_override = 0;
    if (S.active_aspc_idx < S.aspc_count) {
        const OskSscAcousticSpace *sp = &S.aspc[S.active_aspc_idx];
        if (sp->ambient_sound)
            bed_want(sp->ambient_sound, 3, 1.0f, lp);
        aspc_region_override = sp->region_override;
    }
    if (aspc_region_override) {
        for (u32 g = 0; g < S.region_count; g++) {
            if (S.regions[g].form_id != aspc_region_override) continue;
            const OskSscRegion *reg = &S.regions[g];
            S.st.region_count++;
            for (u32 k = 0; k < reg->sound_count; k++) {
                const OskSscRegionSound *rs = &S.rsounds[reg->first_sound + k];
                if (!(rs->flags & wflags) || !(rs->hour_mask & hb)) continue;
                const OskSoundDesc *d = osk_audio_find_desc(rs->sound);
                if (!d) continue;
                if (d->flags & OSK_SDESC_LOOP) bed_want(rs->sound, 1, 1.0f, lp);
                else if (roll && rnd() < rs->chance) oneshot(rs->sound, lp);
            }
            break;
        }
    } else if (cell && !interior) {
        for (u32 r = 0; r < cell->region_count; r++) {
            u32 g = ref_at(cell->first_region + r);
            if (g >= S.region_count)
                continue;
            const OskSscRegion *reg = &S.regions[g];
            S.st.region_count++;
            for (u32 k = 0; k < reg->sound_count; k++) {
                const OskSscRegionSound *rs = &S.rsounds[reg->first_sound + k];
                if (!(rs->flags & wflags) || !(rs->hour_mask & hb))
                    continue;
                const OskSoundDesc *d = osk_audio_find_desc(rs->sound);
                if (!d)
                    continue;
                if (d->flags & OSK_SDESC_LOOP) /* looping descriptor = continuous bed */
                    bed_want(rs->sound, 1, 1.0f, lp);
                else if (roll && rnd() < rs->chance)
                    oneshot(rs->sound, lp);
            }
        }
    }
    /* weather sounds: current weather by transition weight, previous by the rest */
    if (env && !interior) {
        for (int w = 0; w < 2; w++) {
            const u32 wf = w ? env->previous_weather_form_id : env->weather_form_id;
            const f32 weight = w ? 1.0f - env->transition : env->transition;
            if (!wf || weight <= 0.01f || (w && wf == env->weather_form_id))
                continue;
            for (u32 i = 0; i < S.wsound_count; i++) {
                const OskSscWeatherSound *ws = &S.wsounds[i];
                if (ws->weather_form_id != wf || ws->type == OSK_SSC_WS_THUNDER)
                    continue;
                const OskSoundDesc *wd = osk_audio_find_desc(ws->sound);
                if (!wd || !(wd->flags & OSK_SDESC_LOOP))
                    continue; /* non-looping weather sounds are played by the thunder roll below */
                f32 vol = weight;
                if (ws->type == OSK_SSC_WS_PRECIP)
                    vol *= fmaxf(env->rain, env->snow);
                else if (ws->type == OSK_SSC_WS_WIND)
                    vol *= 0.4f + 0.6f * env->wind_speed;
                bed_want(ws->sound, 2, vol, lp);
            }
        }
        /* thunder [M]: Poisson rate grows with activity and frequency */
        if (env->thunder > 0.05f) {
            S.thunder_timer -= in->dt;
            if (S.thunder_timer <= 0.0f) {
                const f32 rate = env->thunder * (0.03f + 0.2f * env->thunder_frequency); /* per second */
                S.thunder_timer = -logf(fmaxf(rnd(), 1e-4f)) / fmaxf(rate, 1e-3f);
                u32 pick[8], np = 0;
                for (u32 i = 0; i < S.wsound_count && np < 8; i++) {
                    const OskSscWeatherSound *ws = &S.wsounds[i];
                    const OskSoundDesc *wd = ws->weather_form_id == env->weather_form_id ? osk_audio_find_desc(ws->sound) : NULL;
                    if (wd && (ws->type == OSK_SSC_WS_THUNDER || !(wd->flags & OSK_SDESC_LOOP)))
                        pick[np++] = ws->sound;
                }
                if (np)
                    oneshot(pick[(u32)(rnd() * (f32)np) % np], lp);
            }
        }
    }
    /* Multi-point water ambient proximity driver (WATR SNAM). */
    if (S.water_pt_count > 0 || S.water_amb_fade > 0.0f) {
        f32 best_gain = 0.0f;
        for (u32 i = 0; i < S.water_pt_count; i++) {
            const OskWaterAudioPoint *wp = &S.water_pts[i];
            const f32 rad = wp->radius > 1.0f ? wp->radius : 1536.0f;
            const f32 dx = wp->pos[0] - lp[0], dy = wp->pos[1] - lp[1], dz = wp->pos[2] - lp[2];
            const f32 dist = sqrtf(dx * dx + dy * dy + dz * dz);
            if (dist >= rad) continue;
            const f32 g = 1.0f - (dist / rad);
            if (g > best_gain) {
                best_gain = g;
                S.water_last_form = wp->water_form_id;
                memcpy(S.water_last_pos, wp->pos, sizeof S.water_last_pos);
            }
        }
        const f32 target_w = best_gain;
        if (target_w > S.water_amb_fade) {
            const f32 step = in->dt / SS_WATER_FADE_IN;
            S.water_amb_fade = S.water_amb_fade + step > target_w ? target_w : S.water_amb_fade + step;
        } else if (target_w < S.water_amb_fade) {
            const f32 step = in->dt / SS_WATER_FADE_OUT;
            S.water_amb_fade = S.water_amb_fade - step < target_w ? target_w : S.water_amb_fade - step;
        }
        if (S.water_amb_fade > 0.01f) {
            u32 wform = S.water_last_form;
            if (!wform && cell) {
                const OskSscCellAcoustic *ca = find_cell_acoustic(cell->form_id);
                if (ca) wform = ca->water_form_id;
            }
            const u32 wsnd = find_water_sound(wform);
            if (wsnd)
                bed_want(wsnd, 4, S.water_amb_fade, S.water_last_pos);
        }
    }
    u32 active = 0;
    for (u32 i = 0; i < SS_MAX_BEDS; i++) {
        Bed *b = &S.beds[i];
        if (!b->voice)
            continue;
        if (!b->keep || !osk_audio_is_playing(b->voice)) {
            osk_audio_stop(b->voice, SS_BED_FADE_OUT);
            memset(b, 0, sizeof *b);
            continue;
        }
        active++;
    }
    S.st.beds_active = active;
}

static OskSoundscapeRefEnabledFn s_ref_enabled_fn;
static void *s_ref_enabled_user;

void osk_soundscape_set_ref_enabled_fn(OskSoundscapeRefEnabledFn fn, void *user)
{
    s_ref_enabled_fn = fn;
    s_ref_enabled_user = user;
}

/* ------------------------------------------------------------------ emitters */
/* A placed sound that is no loop is heard once: when its place comes in, or as a script switches it on (the blow with which a
 * word of the Greybeards comes to the floor, the rumble of Ustengrav's statues, a stab in the back). It is due again once it
 * was switched off, or its place was left. NULL: no room, it is not heard. */
static u8 *once_heard(u32 ref)
{
    u32 at = SS_MAX_ONCE;
    for (u32 i = 0; i < SS_MAX_ONCE; i++) {
        if (S.once[i].ref == ref) { at = i; break; }
        if (!S.once[i].ref && at == SS_MAX_ONCE) at = i;
    }
    if (at == SS_MAX_ONCE)
        return NULL;
    if (S.once[at].ref != ref)
        S.once[at].ref = ref, S.once[at].heard = 0;
    S.once[at].here = 1;
    return &S.once[at].heard;
}
static void add_cell_cands(const OskSscCell *c, const f32 lp[3], int loading, Cand *cand, u32 *n, u32 cap)
{
    if (!c)
        return;
    for (u32 i = 0; i < c->emitter_count; i++) {
        const OskSscEmitter *e = &S.emitters[c->first_emitter + i];
        const int init_dis = (e->flags & 1u) != 0;
        if (s_ref_enabled_fn) {
            if (!s_ref_enabled_fn(s_ref_enabled_user, e->ref_form_id, init_dis))
                continue;
        } else if (init_dis) {
            continue;
        }
        const OskSoundDesc *d = osk_audio_find_desc(e->sound);
        if (!d)
            continue;
        const f32 dx = e->pos[0] - lp[0], dy = e->pos[1] - lp[1], dz = e->pos[2] - lp[2];
        f32 d2 = dx * dx + dy * dy + dz * dz;
        const f32 range = (d->flags & OSK_SDESC_3D) ? d->max_distance : 1024.0f;
        if (!(d->flags & OSK_SDESC_LOOP)) {
            if (loading)
                continue; /* nobody would hear it, and the listener is still where he was */
            u8 *heard = once_heard(e->ref_form_id);
            int sounds = 0;
            for (u32 k = 0; k < SS_MAX_EMIT && !sounds; k++) sounds = S.emit[k].ref == e->ref_form_id;
            if (!heard || (*heard && !sounds))
                continue;
            if (d2 > range * range) *heard = 1; /* it sounded too far away */
        }
        if (d2 > range * range)
            continue;
        for (u32 k = 0; k < SS_MAX_EMIT; k++) /* one that sounds keeps its place against an equally near one */
            if (S.emit[k].ref == e->ref_form_id && S.emit[k].voice) {
                d2 *= 0.8f;
                break;
            }
        if (*n < cap) {
            cand[(*n)++] = (Cand){e, d, d2};
        } else { /* replace the farthest */
            u32 far = 0;
            for (u32 k = 1; k < cap; k++)
                if (cand[k].dist2 > cand[far].dist2)
                    far = k;
            if (d2 < cand[far].dist2)
                cand[far] = (Cand){e, d, d2};
        }
    }
}

static void emitters_update(const OskSoundscapeInput *in, const OskSscCell *cell)
{
    for (u32 i = 0; i < SS_MAX_EMIT; i++)
        if (S.emit[i].ref && S.emit[i].retrigger > 0.0f)
            S.emit[i].retrigger -= in->dt;
    S.scan_timer -= in->dt;
    if (S.scan_timer > 0.0f)
        return;
    S.scan_timer = SS_EMIT_SCAN_PERIOD;
    const f32 *lp = in->listener->pos;
    Cand cand[SS_MAX_EMIT];
    u32 n = 0;
    for (u32 i = 0; i < SS_MAX_ONCE; i++)
        S.once[i].here = 0;
    if (in->world_form_id) {
        const s32 gx = (s32)floorf(lp[0] / 4096.0f), gy = (s32)floorf(lp[1] / 4096.0f);
        for (s32 dy = -1; dy <= 1; dy++)
            for (s32 dx = -1; dx <= 1; dx++)
                add_cell_cands(find_ext_cell(in->world_form_id, gx + dx, gy + dy), lp, in->loading, cand, &n, SS_MAX_EMIT);
    } else {
        add_cell_cands(cell, lp, in->loading, cand, &n, SS_MAX_EMIT);
    }
    for (u32 i = 0; i < SS_MAX_ONCE; i++)
        if (!S.once[i].here)
            S.once[i].ref = 0;
    S.st.emitters_in_range = n;
    for (u32 i = 0; i < SS_MAX_EMIT; i++)
        S.emit[i].keep = 0;
    for (u32 c = 0; c < n; c++) {
        Emit *slot = NULL, *free_slot = NULL;
        for (u32 i = 0; i < SS_MAX_EMIT; i++) {
            if (S.emit[i].ref == cand[c].e->ref_form_id) { slot = &S.emit[i]; break; }
            if (!S.emit[i].ref && !free_slot) free_slot = &S.emit[i];
        }
        if (!slot) {
            if (!free_slot)
                continue;
            slot = free_slot;
            memset(slot, 0, sizeof *slot);
            slot->ref = cand[c].e->ref_form_id;
            slot->looping = (cand[c].d->flags & OSK_SDESC_LOOP) != 0;
        }
        slot->keep = 1;
        if (!osk_audio_is_playing(slot->voice)) {
            u8 *heard = slot->looping ? NULL : once_heard(slot->ref);
            slot->voice = 0;
            if (heard && *heard) {
                slot->keep = 0; /* it is over */
            } else if (slot->retrigger <= 0.0f) {
                slot->voice = osk_audio_play_desc_ex(cand[c].d, cand[c].e->pos, 1.0f, slot->looping ? 1.0f : 0.0f);
                if (slot->voice) {
                    S.st.emitters_started++;
                    if (heard)
                        *heard = 1;
                }
                slot->retrigger = 1.0f;
            }
        }
    }
    /* Multi-point water ambient proximity driver (WATR SNAM) lives in ambience_update. */
    u32 active = 0;
    for (u32 i = 0; i < SS_MAX_EMIT; i++) {
        if (!S.emit[i].ref)
            continue;
        if (!S.emit[i].keep) {
            osk_audio_stop(S.emit[i].voice, 0.5f);
            memset(&S.emit[i], 0, sizeof S.emit[i]);
            continue;
        }
        active += S.emit[i].voice != 0;
    }
    S.st.emitters_active = active;
}

/* ------------------------------------------------------------------ footsteps */
static const OskSscFootstep *footstep_row(u32 crc)
{
    u32 lo = 0, hi = S.step_count;
    while (lo < hi) {
        u32 mid = lo + (hi - lo) / 2;
        if (S.steps[mid].material_crc < crc)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (lo < S.step_count && S.steps[lo].material_crc == crc)
        return &S.steps[lo];
    return S.step_count && S.steps[0].material_crc == 0 ? &S.steps[0] : NULL;
}

const char *osk_soundscape_armor_footstep_name(u8 armor_weight, int gait)
{
    if (armor_weight == OSK_FOOT_HEAVY)
        return gait == 2 ? "FSTArmorHeavySneak" : gait == 1 ? "FSTArmorHeavyRun" : "FSTArmorHeavyWalk";
    if (armor_weight == OSK_FOOT_LIGHT)
        return gait == 2 ? "FSTArmorLightSneak" : gait == 1 ? "FSTArmorLightRun" : "FSTArmorLightWalk";
    return NULL;
}

static void play_step_ex(const OskSoundscapeInput *in, int gait, int hard_landing)
{
    const OskSscFootstep *row = footstep_row(in->ground_material);
    if (!row)
        return;
    const u32 snd = gait == 2 ? row->sneak : gait == 1 ? row->run : row->walk;
    const OskSoundDesc *d = snd ? osk_audio_find_desc(snd) : NULL;
    if (!d)
        return;
    f32 pos[3] = {in->player_pos[0], in->player_pos[1], in->player_pos[2]};
    const f32 base_vol = gait == 2 ? 0.5f : 1.0f;
    const f32 wt_vol = in->armor_weight == OSK_FOOT_HEAVY ? 1.15f : in->armor_weight == OSK_FOOT_BARE ? 0.85f : 1.0f;
    const f32 land_boost = hard_landing ? 1.35f : 1.0f;
    OskVoice v = osk_audio_play_desc(d, pos, base_vol * wt_vol * land_boost);
    if (v) {
        if (hard_landing)
            osk_audio_set_pitch(v, in->armor_weight == OSK_FOOT_HEAVY ? 0.78f : 0.85f);
        else if (in->armor_weight == OSK_FOOT_HEAVY)
            osk_audio_set_pitch(v, 0.88f); /* heavier boot thud */
        S.st.footsteps++;
        if (hard_landing)
            S.st.hard_landings++;
    }
    /* Optional armor clank/foley layer for Heavy / Light armor */
    const char *armor_edid = osk_soundscape_armor_footstep_name(in->armor_weight, gait);
    if (armor_edid) {
        const OskSoundDesc *ad = osk_audio_find_desc_by_name(armor_edid);
        if (ad)
            osk_audio_play_desc(ad, pos, (gait == 2 ? 0.4f : 0.85f) * land_boost);
    }
    S.step_foot ^= 1u;
}

static void play_step(const OskSoundscapeInput *in, int gait)
{
    play_step_ex(in, gait, 0);
}

static void footsteps_update(const OskSoundscapeInput *in)
{
    if (!in->player_active) {
        S.was_grounded = 0;
        return;
    }
    const f32 speed = sqrtf(in->player_vel[0] * in->player_vel[0] + in->player_vel[1] * in->player_vel[1]);
    const int gait = in->sneaking ? 2 : (speed > 260.0f || in->sprinting) ? 1 : 0;
    const int landed_ev = (in->landed && in->land_vz < -150.0f);
    const int landed_fb = (in->grounded && !S.was_grounded && in->player_vel[2] < -150.0f);
    if (landed_ev || landed_fb) {
        const f32 lvz = landed_ev ? in->land_vz : in->player_vel[2];
        const int hard = (-lvz >= SS_HARD_LAND_VEL); /* fHardLandingDamageThreshold = 500.0 */
        play_step_ex(in, 1, hard); /* landing */
    }
    S.was_grounded = in->grounded;
    if (!in->grounded || speed < 20.0f) {
        S.step_dist = fminf(S.step_dist, 30.0f); /* first step comes soon after starting to move */
        return;
    }
    /* stride grows with speed [M]: ~1.7 steps/s at a 100 u/s walk, ~3 steps/s at a 350 u/s run */
    const f32 stride = 40.0f + 0.2f * speed;
    S.step_dist += speed * in->dt;
    if (S.step_dist >= stride) {
        S.step_dist -= stride;
        if (S.step_dist > stride)
            S.step_dist = 0.0f;
        play_step(in, gait);
    }
}

static f32 ramp_toward(f32 cur, f32 target, f32 dt, f32 t_in, f32 t_out)
{
    if (!(dt > 0.0f))
        return cur;
    if (target > cur) {
        const f32 step = t_in > 0.0f ? dt / t_in : 1.0f;
        return cur + step >= target ? target : cur + step;
    }
    if (target < cur) {
        const f32 step = t_out > 0.0f ? dt / t_out : 1.0f;
        return cur - step <= target ? target : cur - step;
    }
    return cur;
}

/* ------------------------------------------------------------------ update */
void osk_soundscape_update(const OskSoundscapeInput *in)
{
    if (!osk_audio_state || !in || !in->listener)
        return;
    if (!S.tried)
        init_from_pak(in->data_root);
    if (!S.enabled)
        return;
    const u64 t0 = osk_time_us();
    const f32 hour = in->env ? in->env->hour : in->hour;
    const u64 hb = hour_bit(hour);
    const f32 *lp = in->listener->pos;
    const OskSscCell *cell;
    if (in->world_form_id)
        cell = find_ext_cell(in->world_form_id, (s32)floorf(lp[0] / 4096.0f), (s32)floorf(lp[1] / 4096.0f));
    else
        cell = find_int_cell(in->interior_cell ? in->interior_cell : S.attached_interior);

    /* Active cell / phantom ASPC + REVB I3DL2 reverb with smooth fReverbTransitionTime crossfade. */
    S.last_interior = in->world_form_id == 0;
    u32 target_aspc = OSK_SSC_NONE;
    if (S.override_aspc_form)
        target_aspc = find_aspc_index(S.override_aspc_form);
    else if (cell) {
        if (cell->form_id != S.cached_ac_cell) {
            S.cached_ac_cell = cell->form_id;
            S.cached_ac_aspc_idx = OSK_SSC_NONE;
            const OskSscCellAcoustic *ca = find_cell_acoustic(cell->form_id);
            if (ca && ca->acoustic_space_index < S.aspc_count)
                S.cached_ac_aspc_idx = ca->acoustic_space_index;
        }
        target_aspc = S.cached_ac_aspc_idx;
    }
    S.active_aspc_idx = target_aspc;
    if (target_aspc < S.aspc_count && S.aspc[target_aspc].reverb_index < S.reverb_count) {
        const u32 ridx = S.aspc[target_aspc].reverb_index;
        S.reverb_fade = ramp_toward(S.reverb_fade, 1.0f, in->dt, S.reverb_trans_sec, SS_AS_FADE_OUT);
        if (ridx != S.last_revb_idx) {
            osk_audio_set_reverb_ssc(&S.reverbs[ridx], S.reverb_trans_sec);
            S.last_revb_idx = ridx;
            S.reverb_sent = 1.0f;
        }
    } else {
        if (S.last_revb_idx != OSK_SSC_NONE) {
            S.last_revb_idx = OSK_SSC_NONE;
            S.reverb_sent = -1.0f; /* the mixer still has the last room's REVB */
        }
        /* No acoustic space: Skyrim's default room (DefaultReverb) has every level at -100 dB, inside as outside. */
        S.reverb_fade = ramp_toward(S.reverb_fade, 0.0f, in->dt, SS_AS_FADE_IN, S.reverb_trans_sec);
        if (S.reverb_sent != 0.0f) {
            osk_audio_set_reverb_ssc(NULL, S.reverb_trans_sec);
            S.reverb_sent = 0.0f;
        }
    }

    /* Underwater fade (3.0s in / 5.0s out), menu attenuation (0.5s / 0.5s), non-dialog voice ducking (1.0s / 1.5s) */
    S.water_fade = ramp_toward(S.water_fade, in->underwater ? 1.0f : 0.0f, in->dt, SS_WATER_FADE_IN, SS_WATER_FADE_OUT);
    S.menu_fade = ramp_toward(S.menu_fade, in->in_menu ? 1.0f : 0.0f, in->dt, SS_MENU_FADE_IN, SS_MENU_FADE_OUT);
    S.duck_fade = ramp_toward(S.duck_fade, in->in_dialogue ? 1.0f : 0.0f, in->dt, SS_DUCK_FADE_IN, SS_DUCK_FADE_OUT);
    osk_audio_set_underwater(S.water_fade);
    {
        const f32 menu_world = 1.0f - 0.65f * S.menu_fade;
        const f32 menu_music = 1.0f - 0.35f * S.menu_fade;
        const f32 dlg_duck = 1.0f - 0.65f * S.duck_fade;
        osk_audio_set_category_duck(OSK_SCAT_SFX, menu_world * dlg_duck);
        osk_audio_set_category_duck(OSK_SCAT_AMBIENT, menu_world * dlg_duck);
        osk_audio_set_category_duck(OSK_SCAT_MUSIC, menu_music * dlg_duck);
        osk_audio_set_category_duck(OSK_SCAT_VOICE, menu_world);
        osk_audio_set_category_duck(OSK_SCAT_UI, 1.0f);
    }
    if (in->player_active)
        osk_audio_set_listener_velocity(in->player_vel);

    music_update(in, cell, hb);
    ambience_update(in, cell, hb);
    emitters_update(in, cell);
    footsteps_update(in);

    const u32 us = (u32)(osk_time_us() - t0);
    S.st.update_us_last = us;
    if (us > S.st.update_us_peak)
        S.st.update_us_peak = us;
    S.log_timer += in->dt;
    if (S.log_timer >= 20.0f) { /* periodic summary for emulator/device logs */
        S.log_timer = 0.0f;
        OskAudioStats as;
        osk_audio_get_stats(&as);
        OSK_LOGI("soundscape: cell regions %u beds %u one-shots %u emitters %u/%u (started %u) steps %u | "
                 "voices %u streams %u mix last %u us peak %u us underruns %u | update peak %u us",
                 S.st.region_count, S.st.beds_active, S.st.oneshots_played, S.st.emitters_active,
                 S.st.emitters_in_range, S.st.emitters_started, S.st.footsteps, as.active_voices, as.active_streams,
                 as.mix_us_last, as.mix_us_peak, as.underruns, S.st.update_us_peak);
    }
}
