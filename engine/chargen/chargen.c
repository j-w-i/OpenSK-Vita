/* engine/chargen (T-CHARGEN): see chargen.h. */
#include "chargen/chargen.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <osk/mesh.h>
#include <osk/skin.h>

#include "asset/pak.h"
#include "asset/stream.h"
#include "core/log.h"
#include "core/mem.h"
#include "core/profile.h"

static struct {
    u8 *mem;
    u32 size;
    const OskCgIndex *ix;
    const OskCgRace *races;
    const OskCgPart *parts;
    const OskCgPreset *presets;
    const OskCgColor *colors;
    const OskCgTint *tints;
    const u32 *list;
    const u32 *labels;
    const char *strings;
    u32 build_serial;
    /* morph names of the current face part (type preset counts) */
    u32 face_form;
    u16 nose_types, eye_types, lip_types;
    OskCgCreatureForm creature_form;
} G;

/* ------------------------------------------------------------------ pak reads */
/* Files of the look the race menu is about to show, streamed in ahead (osk_cg_prefetch): read from the card while the
 * menu opens or a slider moves, they held one frame for 150 ms on the Vita. */
#define AHEAD_MAX 64u
#define AHEAD_KEEP (3u << 20) /* files the look no longer needs stay up to this much together */
typedef struct Ahead {
    u64 key;
    void *data;
    u32 size, use;
    OskStreamId sid; /* 0 = done */
    u8 ok;
} Ahead;
static struct { Ahead e[AHEAD_MAX]; u32 use, bytes; } R;

static Ahead *ahead_find(u64 key) {
    for (u32 i = 0; i < AHEAD_MAX; i++)
        if (R.e[i].key == key) return &R.e[i];
    return NULL;
}

static void ahead_free(Ahead *a) {
    if (a->data) {
        R.bytes -= a->size;
        osk_mem_track(OSK_MEM_ACTORS, -(ptrdiff_t)a->size);
        free(a->data);
    }
    memset(a, 0, sizeof *a);
}

static void ahead_done(void *user, OskStreamId id, OskResult result, void *dst, u32 size) {
    (void)user, (void)size;
    for (u32 i = 0; i < AHEAD_MAX; i++)
        if (R.e[i].key && R.e[i].sid == id) {
            R.e[i].sid = 0;
            R.e[i].ok = result == OSK_OK;
            return;
        }
    free(dst); /* dropped while it was being read (osk_cg_prefetch_end) */
}

static void *read_key(u64 key, u32 *size) {
    OskPak *pak = NULL;
    const OskPakEntry *e = osk_assets_find(key, &pak);
    if (!e || !e->size) return NULL;
    void *p = malloc(e->size);
    if (!p) return NULL;
    const Ahead *a = ahead_find(key);
    if (a && a->ok && a->size == e->size) {
        memcpy(p, a->data, e->size);
    } else if (osk_pak_read_sync(pak, e, 0, p, e->size) != (s64)e->size) {
        free(p);
        return NULL;
    }
    *size = e->size;
    return p;
}

/* 1 = `key` needs no waiting for: read, or not to be had this way (read_key reads it itself). */
static int ahead_want(u64 key) {
    if (!key) return 1;
    Ahead *a = ahead_find(key);
    if (a) {
        a->use = R.use;
        return a->sid == 0;
    }
    OskPak *pak = NULL;
    const OskPakEntry *e = osk_assets_find(key, &pak);
    if (!e || !e->size || (e->flags & OSK_PAK_F_LZ4)) return 1;
    while (R.bytes + e->size > AHEAD_KEEP) { /* the longest unused goes; what this look needs stays */
        Ahead *old = NULL;
        for (u32 i = 0; i < AHEAD_MAX; i++)
            if (R.e[i].key && !R.e[i].sid && R.e[i].use != R.use && (!old || R.e[i].use < old->use)) old = &R.e[i];
        if (!old) break;
        ahead_free(old);
    }
    a = ahead_find(0);
    void *d = a ? malloc(e->size) : NULL;
    if (!d) return 1;
    const OskStreamId sid = osk_stream_request_entry(pak, e, 0, d, e->size, 0x7ffffe20u, ahead_done, NULL);
    if (!sid) {
        free(d);
        return 1;
    }
    *a = (Ahead){.key = key, .data = d, .size = e->size, .use = R.use, .sid = sid};
    R.bytes += e->size;
    osk_mem_track(OSK_MEM_ACTORS, (ptrdiff_t)e->size);
    return 0;
}

void osk_cg_prefetch_end(void) {
    for (u32 i = 0; i < AHEAD_MAX; i++) {
        Ahead *a = &R.e[i];
        if (a->sid && osk_stream_cancel(a->sid) == 0) { /* being read: ahead_done frees it */
            R.bytes -= a->size;
            osk_mem_track(OSK_MEM_ACTORS, -(ptrdiff_t)a->size);
            a->data = NULL;
        }
        ahead_free(a);
    }
}

int osk_cg_init(void) {
    osk_cg_shutdown();
    u32 n = 0;
    u8 *m = (u8 *)read_key(osk_cg_index_key(), &n);
    if (!m) {
        OSK_LOGI("chargen: no chargen.osk index (character creation off)");
        return -1;
    }
    const OskCgIndex *ix = (const OskCgIndex *)m;
    int ok = n >= sizeof *ix && ix->magic == OSK_CG_MAGIC && ix->version == OSK_CG_VERSION &&
             ix->label_count >= OSK_CG_LABEL_COUNT && (u64)ix->races_off + ix->race_count * sizeof(OskCgRace) <= n &&
             (u64)ix->parts_off + ix->part_count * sizeof(OskCgPart) <= n &&
             (u64)ix->presets_off + ix->preset_count * sizeof(OskCgPreset) <= n &&
             (u64)ix->colors_off + ix->color_count * sizeof(OskCgColor) <= n &&
             (u64)ix->tints_off + (u64)ix->tint_count * sizeof(OskCgTint) <= n && (u64)ix->list_off + 4ull * ix->list_count <= n &&
             (u64)ix->labels_off + 4ull * ix->label_count <= n && (u64)ix->strings_off + ix->strings_size <= n &&
             ix->strings_size > 0 && m[ix->strings_off + ix->strings_size - 1] == 0;
    if (!ok) {
        OSK_LOGW("chargen: index invalid (%u bytes)", (unsigned)n);
        free(m);
        return -1;
    }
    G.mem = m;
    G.size = n;
    G.ix = ix;
    G.races = (const OskCgRace *)(m + ix->races_off);
    G.parts = (const OskCgPart *)(m + ix->parts_off);
    G.presets = (const OskCgPreset *)(m + ix->presets_off);
    G.colors = (const OskCgColor *)(m + ix->colors_off);
    G.tints = (const OskCgTint *)(m + ix->tints_off);
    G.list = (const u32 *)(m + ix->list_off);
    G.labels = (const u32 *)(m + ix->labels_off);
    G.strings = (const char *)(m + ix->strings_off);
    osk_mem_track(OSK_MEM_ACTORS, (ptrdiff_t)n);
    OSK_LOGI("chargen: %u races, %u head parts, %u presets, %u colours, %u tints (%u KB index)", ix->race_count,
             ix->part_count, ix->preset_count, ix->color_count, (unsigned)ix->tint_count, (unsigned)(n >> 10));
    return 0;
}

void osk_cg_shutdown(void) {
    osk_cg_prefetch_end();
    if (G.mem) {
        osk_mem_track(OSK_MEM_ACTORS, -(ptrdiff_t)G.size);
        free(G.mem);
    }
    u32 serial = G.build_serial;
    memset(&G, 0, sizeof G);
    G.build_serial = serial;
}

int osk_cg_ready(void) { return G.ix != NULL; }
const OskCgIndex *osk_cg_index(void) { return G.ix; }

const char *osk_cg_str(u32 off) {
    if (!G.ix || !off || off >= G.ix->strings_size) return "";
    return G.strings + off;
}

const char *osk_cg_label(u32 id) { return G.ix && id < G.ix->label_count ? osk_cg_str(G.labels[id]) : ""; }
u32 osk_cg_race_count(void) { return G.ix ? G.ix->race_count : 0; }
const OskCgRace *osk_cg_race(u32 i) { return G.ix && i < G.ix->race_count ? &G.races[i] : NULL; }

int osk_cg_race_find(u32 form) {
    for (u32 i = 0; G.ix && i < G.ix->race_count; i++)
        if (G.races[i].form == form) return (int)i;
    return -1;
}

static u32 lst(u32 i) { return G.ix && i < G.ix->list_count ? G.list[i] : 0; }

const OskCgPart *osk_cg_part_find(u32 form) {
    u32 lo = 0, hi = G.ix ? G.ix->part_count : 0;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if (G.parts[mid].form == form) return &G.parts[mid];
        if (G.parts[mid].form < form) lo = mid + 1;
        else hi = mid;
    }
    return NULL;
}

static const OskCgColor *color_at(u32 i) { return G.ix && i < G.ix->color_count ? &G.colors[i] : NULL; }

/* ------------------------------------------------------------------ slider tables */
static const u8 kCat[OSK_CG_S_COUNT] = {
    [OSK_CG_S_SEX] = OSK_CG_CAT_BODY, [OSK_CG_S_WEIGHT] = OSK_CG_CAT_BODY, [OSK_CG_S_AGE] = OSK_CG_CAT_HEAD,
    [OSK_CG_S_PRESETS] = OSK_CG_CAT_BODY, [OSK_CG_S_SKIN_TONE] = OSK_CG_CAT_BODY, [OSK_CG_S_NOSE_TYPE] = OSK_CG_CAT_FACE,
    [OSK_CG_S_EYE_SHAPE] = OSK_CG_CAT_EYES, [OSK_CG_S_EYE_COLOR] = OSK_CG_CAT_EYES, [OSK_CG_S_BROW_TYPE] = OSK_CG_CAT_BROW,
    [OSK_CG_S_MOUTH_SHAPE] = OSK_CG_CAT_MOUTH, [OSK_CG_S_HAIR] = OSK_CG_CAT_HEAD, [OSK_CG_S_HAIR_COLOR] = OSK_CG_CAT_HEAD,
    [OSK_CG_S_FACIAL_HAIR] = OSK_CG_CAT_HEAD, [OSK_CG_S_FACIAL_HAIR_COLOR] = OSK_CG_CAT_HEAD,
    [OSK_CG_S_SCARS] = OSK_CG_CAT_HEAD, [OSK_CG_S_WAR_PAINT] = OSK_CG_CAT_HEAD, [OSK_CG_S_WAR_PAINT_COLOR] = OSK_CG_CAT_HEAD,
    [OSK_CG_S_COMPLEXION] = OSK_CG_CAT_HEAD, [OSK_CG_S_COMPLEXION_COLOR] = OSK_CG_CAT_HEAD, [OSK_CG_S_DIRT] = OSK_CG_CAT_HEAD,
    [OSK_CG_S_DIRT_COLOR] = OSK_CG_CAT_HEAD, [OSK_CG_S_NOSE_LENGTH] = OSK_CG_CAT_FACE, [OSK_CG_S_NOSE_HEIGHT] = OSK_CG_CAT_FACE,
    [OSK_CG_S_JAW_WIDTH] = OSK_CG_CAT_FACE, [OSK_CG_S_JAW_HEIGHT] = OSK_CG_CAT_FACE, [OSK_CG_S_JAW_FORWARD] = OSK_CG_CAT_FACE,
    [OSK_CG_S_CHEEK_HEIGHT] = OSK_CG_CAT_FACE, [OSK_CG_S_CHEEK_WIDTH] = OSK_CG_CAT_FACE, [OSK_CG_S_EYE_WIDTH] = OSK_CG_CAT_EYES,
    [OSK_CG_S_EYE_HEIGHT] = OSK_CG_CAT_EYES, [OSK_CG_S_BROW_HEIGHT] = OSK_CG_CAT_BROW, [OSK_CG_S_BROW_WIDTH] = OSK_CG_CAT_BROW,
    [OSK_CG_S_BROW_FORWARD] = OSK_CG_CAT_BROW, [OSK_CG_S_MOUTH_HEIGHT] = OSK_CG_CAT_MOUTH,
    [OSK_CG_S_MOUTH_FORWARD] = OSK_CG_CAT_MOUTH, [OSK_CG_S_CHIN_WIDTH] = OSK_CG_CAT_FACE, [OSK_CG_S_CHIN_LENGTH] = OSK_CG_CAT_FACE,
    [OSK_CG_S_CHIN_FORWARD] = OSK_CG_CAT_FACE, [OSK_CG_S_EYE_DEPTH] = OSK_CG_CAT_EYES, [OSK_CG_S_LIP_COLOR] = OSK_CG_CAT_MOUTH,
    [OSK_CG_S_CHEEK_COLOR] = OSK_CG_CAT_FACE, [OSK_CG_S_EYELINER_COLOR] = OSK_CG_CAT_EYES, [OSK_CG_S_EYE_SHADOW] = OSK_CG_CAT_EYES,
    [OSK_CG_S_EYE_TINT] = OSK_CG_CAT_EYES, [OSK_CG_S_LAUGH_LINES] = OSK_CG_CAT_FACE,
    [OSK_CG_S_CHEEK_COLOR_LOWER] = OSK_CG_CAT_FACE, [OSK_CG_S_NOSE_COLOR] = OSK_CG_CAT_FACE, [OSK_CG_S_CHIN_COLOR] = OSK_CG_CAT_FACE,
    [OSK_CG_S_NECK_COLOR] = OSK_CG_CAT_FACE, [OSK_CG_S_FOREHEAD_COLOR] = OSK_CG_CAT_FACE};

/* Morph sliders: .tri morph for +1 and for -1 (empty = none in the vanilla tris). */
static const char *const kMorph[OSK_CG_S_MORPH_COUNT][2] = {
    {"NoseLong", "NoseShort"},   {"NoseUp", "NoseDown"},     {"JawWide", "JawNarrow"},     {"JawUp", "JawDown"},
    {"JawForward", "JawBack"},   {"CheeksUp", "CheeksDown"}, {"CheeksOut", "CheeksIn"},    {"EyesMoveOut", "EyesMoveIn"},
    {"EyesMoveUp", "EyesMoveDown"}, {"BrowUp", "BrowDown"},  {"BrowOut", "BrowIn"},        {"BrowForward", "BrowBack"},
    {"LipMoveUp", "LipMoveDown"}, {"LipMoveOut", "LipMoveIn"}, {"ChinWide", "ChinThin"},    {"ChinMoveDown", "ChinMoveUp"},
    {"Underbite", "Overbite"},   {"EyesForward", "EyesBack"}};

/* NPC_ NAM9 (19 floats) -> slider and sign. The order follows the record layout; the sign convention (positive =
 * first-named direction of each NAM9 pair: Long, Up, Narrow, Forward, In ...) is not verified against the game. */
static const s8 kNam9Slider[OSK_CG_FACE_MORPHS] = {
    OSK_CG_S_NOSE_LENGTH, OSK_CG_S_NOSE_HEIGHT, OSK_CG_S_JAW_HEIGHT,   OSK_CG_S_JAW_WIDTH,     OSK_CG_S_JAW_FORWARD,
    OSK_CG_S_CHEEK_HEIGHT, OSK_CG_S_CHEEK_WIDTH, OSK_CG_S_EYE_HEIGHT, OSK_CG_S_EYE_WIDTH,     OSK_CG_S_BROW_HEIGHT,
    OSK_CG_S_BROW_WIDTH,  OSK_CG_S_BROW_FORWARD, OSK_CG_S_MOUTH_HEIGHT, OSK_CG_S_MOUTH_FORWARD, OSK_CG_S_CHIN_WIDTH,
    OSK_CG_S_CHIN_LENGTH, OSK_CG_S_CHIN_FORWARD, OSK_CG_S_EYE_DEPTH, -1};
static const s8 kNam9Sign[OSK_CG_FACE_MORPHS] = {1, 1, 1, -1, 1, 1, -1, 1, -1, 1, -1, 1, 1, -1, -1, -1, 1, 1, 0};
/* Consistency: a NAM9 entry with a slider has sign +-1, the unused last one 0 (checked at compile time where possible,
 * and by tests/actor_race_stats_test.cpp through osk_cg_nam9_map). */
typedef char osk_cg_nam9_size_check[(sizeof kNam9Sign == OSK_CG_FACE_MORPHS && sizeof kNam9Slider == OSK_CG_FACE_MORPHS) ? 1 : -1];
int osk_cg_nam9_map(u32 i, int *slider, int *sign) {
    if (i >= OSK_CG_FACE_MORPHS) return 0;
    if (slider) *slider = kNam9Slider[i];
    if (sign) *sign = kNam9Sign[i];
    return 1;
}

/* Tint colour sliders -> tint type. */
static int tint_type_of(u32 s) {
    switch (s) {
    case OSK_CG_S_SKIN_TONE: return OSK_CG_TINT_SKIN_TONE;
    case OSK_CG_S_LIP_COLOR: return OSK_CG_TINT_LIP;
    case OSK_CG_S_CHEEK_COLOR: return OSK_CG_TINT_CHEEK;
    case OSK_CG_S_EYELINER_COLOR: return OSK_CG_TINT_EYELINER;
    case OSK_CG_S_EYE_SHADOW: return OSK_CG_TINT_EYE_UPPER;
    case OSK_CG_S_EYE_TINT: return OSK_CG_TINT_EYE_LOWER;
    case OSK_CG_S_LAUGH_LINES: return OSK_CG_TINT_FROWN;
    case OSK_CG_S_CHEEK_COLOR_LOWER: return OSK_CG_TINT_CHEEK_LOWER;
    case OSK_CG_S_NOSE_COLOR: return OSK_CG_TINT_NOSE;
    case OSK_CG_S_CHIN_COLOR: return OSK_CG_TINT_CHIN;
    case OSK_CG_S_NECK_COLOR: return OSK_CG_TINT_NECK;
    case OSK_CG_S_FOREHEAD_COLOR: return OSK_CG_TINT_FOREHEAD;
    default: return -1;
    }
}

/* Multi-layer tint types: a "which layer" slider (0 = none) + a colour slider. */
static int layer_type_of(u32 s, u32 *color_slider) {
    switch (s) {
    case OSK_CG_S_WAR_PAINT: *color_slider = OSK_CG_S_WAR_PAINT_COLOR; return OSK_CG_TINT_WAR_PAINT;
    case OSK_CG_S_DIRT: *color_slider = OSK_CG_S_DIRT_COLOR; return OSK_CG_TINT_DIRT;
    case OSK_CG_S_COMPLEXION: *color_slider = OSK_CG_S_COMPLEXION_COLOR; return OSK_CG_TINT_NONE; /* freckles etc. */
    default: return -1;
    }
}

static const OskCgRaceSex *rsex(const OskCgLook *l) {
    int r = osk_cg_race_find(l->race);
    return r >= 0 ? &G.races[r].sex[l->female ? 1 : 0] : NULL;
}

/* k-th tint layer of `type` for the look's race/sex (index into G.tints), -1 when none. */
static int tint_nth(const OskCgRaceSex *rs, int type, u32 k) {
    for (u32 i = 0; rs && i < rs->tints_count; i++) {
        u32 t = rs->tints_first + i;
        if (t < G.ix->tint_count && G.tints[t].type == type && k-- == 0) return (int)t;
    }
    return -1;
}
static u32 tint_count_of(const OskCgRaceSex *rs, int type) {
    u32 n = 0;
    while (tint_nth(rs, type, n) >= 0) n++;
    return n;
}

/* Default preset of a tint: TIND is either an index or the low 16 bits of a CLFM form. */
static u32 tint_default(const OskCgTint *t) {
    if (t->default_preset < t->presets_count) return t->default_preset;
    for (u32 i = 0; i < t->presets_count; i++) {
        const OskCgColor *c = color_at(lst(t->presets_first + i * 3));
        if (c && (c->form & 0xFFFFu) == (t->default_preset & 0xFFFFu)) return i;
    }
    return 0;
}

/* Head parts of `type` usable by the look (playable, sex, race), in list order: pass 0 the parts with a mesh, pass 1
 * the playable parts without a model, which are the game's own "none" entries (HairKhajiit00, HairArgonianMale00,
 * BrowsMaleHumanoid12NoBrow: issue 4, no bald Khajiit). They come last so that the indices saved looks hold keep their
 * part; facial hair and scars have the menu's own "none" (index 0) instead. */
static int part_ok(const OskCgPart *p, const OskCgLook *l, int type, int pass) {
    if (p->type != type || !(p->flags & OSK_CG_HPF_PLAYABLE)) return 0;
    if (!(p->flags & OSK_CG_HPF_HAS_MESH) != (pass == 1)) return 0;
    if (pass == 1 && (type == OSK_CG_HP_FACIAL_HAIR || type == OSK_CG_HP_SCAR)) return 0;
    if (p->flags & (OSK_CG_HPF_MALE | OSK_CG_HPF_FEMALE))
        if (!(p->flags & (l->female ? OSK_CG_HPF_FEMALE : OSK_CG_HPF_MALE))) return 0;
    for (u32 i = 0; i < p->races_count; i++)
        if (lst(p->races_first + i) == l->race) return 1;
    return 0;
}
static const OskCgPart *part_nth(const OskCgLook *l, int type, u32 k) {
    for (int pass = 0; pass < 2; pass++)
        for (u32 i = 0; G.ix && i < G.ix->part_count; i++)
            if (part_ok(&G.parts[i], l, type, pass) && k-- == 0) return &G.parts[i];
    return NULL;
}
static int part_index(const OskCgLook *l, int type, u32 form) {
    u32 k = 0;
    for (int pass = 0; pass < 2; pass++)
        for (u32 i = 0; G.ix && i < G.ix->part_count; i++)
            if (part_ok(&G.parts[i], l, type, pass)) {
                if (G.parts[i].form == form) return (int)k;
                k++;
            }
    return -1;
}
static u32 part_count(const OskCgLook *l, int type) {
    u32 n = 0;
    for (int pass = 0; pass < 2; pass++)
        for (u32 i = 0; G.ix && i < G.ix->part_count; i++) n += (u32)part_ok(&G.parts[i], l, type, pass);
    return n;
}

/* Slider -> head part type (list sliders), `none` = 1 when index 0 means "no part". */
static int part_type_of(u32 s, int *none) {
    *none = 0;
    switch (s) {
    case OSK_CG_S_HAIR: return OSK_CG_HP_HAIR;
    case OSK_CG_S_EYE_COLOR: return OSK_CG_HP_EYES;
    case OSK_CG_S_BROW_TYPE: return OSK_CG_HP_BROWS;
    case OSK_CG_S_FACIAL_HAIR: *none = 1; return OSK_CG_HP_FACIAL_HAIR;
    case OSK_CG_S_SCARS: *none = 1; return OSK_CG_HP_SCAR;
    default: return -1;
    }
}

/* Counts NoseType<n> / EyesType<n> / LipType<n> morphs of the race face part (max n). */
static void face_types(const OskCgRaceSex *rs) {
    if (!rs || G.face_form == rs->face_part) return;
    G.face_form = rs->face_part;
    G.nose_types = G.eye_types = G.lip_types = 0;
    const OskCgPart *fp = osk_cg_part_find(rs->face_part);
    if (!fp || !fp->model_id) return;
    u32 n = 0;
    u8 *m = (u8 *)read_key(osk_cg_morph_key(fp->model_id), &n);
    if (!m) return;
    const OskCgMorphHeader *h = (const OskCgMorphHeader *)m;
    if (n >= sizeof *h && h->magic == OSK_CG_MORPH_MAGIC && (u64)h->morphs_off + h->morph_count * sizeof(OskCgMorph) <= n) {
        const OskCgMorph *mo = (const OskCgMorph *)(m + h->morphs_off);
        for (u32 i = 0; i < h->morph_count; i++) {
            int v = 0;
            if (sscanf(mo[i].name, "NoseType%d", &v) == 1 && v > G.nose_types) G.nose_types = (u16)v;
            if (sscanf(mo[i].name, "EyesType%d", &v) == 1 && v > G.eye_types) G.eye_types = (u16)v;
            if (sscanf(mo[i].name, "LipType%d", &v) == 1 && v > G.lip_types) G.lip_types = (u16)v;
        }
    }
    free(m);
}

void osk_cg_slider_info(const OskCgLook *l, u32 s, OskCgSlider *o) {
    memset(o, 0, sizeof *o);
    if (s >= OSK_CG_S_COUNT || !G.ix) return;
    const OskCgRaceSex *rs = rsex(l);
    if (!rs) return;
    o->category = kCat[s];
    o->step = 1;
    int none, pt = part_type_of(s, &none), tt = tint_type_of(s);
    u32 cs;
    int lt = layer_type_of(s, &cs);
    u32 n = 0;
    if (s == OSK_CG_S_SEX) n = 2;
    else if (s == OSK_CG_S_PRESETS) n = rs->presets_count;
    else if (s == OSK_CG_S_HAIR_COLOR) n = rs->hair_count;
    else if (s == OSK_CG_S_FACIAL_HAIR_COLOR) n = rs->hair_count ? rs->hair_count + 1u : 0; /* 0 = match hair color */
    else if (s == OSK_CG_S_WEIGHT) { o->kind = OSK_CG_SK_RANGE; o->min = 0; o->max = 100; o->step = 5; return; }
    else if (s >= OSK_CG_S_NOSE_LENGTH && s <= OSK_CG_S_EYE_DEPTH) {
        o->kind = OSK_CG_SK_RANGE; o->min = -100; o->max = 100; o->step = 10; return;
    } else if (s == OSK_CG_S_NOSE_TYPE || s == OSK_CG_S_EYE_SHAPE || s == OSK_CG_S_MOUTH_SHAPE) {
        face_types(rs);
        n = 1u + (s == OSK_CG_S_NOSE_TYPE ? G.nose_types : s == OSK_CG_S_EYE_SHAPE ? G.eye_types : G.lip_types);
        if (n < 2) n = 0;
    } else if (pt >= 0) {
        n = part_count(l, pt) + (u32)none;
        if (n <= (u32)none) n = 0;
    } else if (tt >= 0) {
        int t = tint_nth(rs, tt, 0);
        n = t >= 0 ? G.tints[t].presets_count : 0;
    } else if (lt >= 0) {
        n = tint_count_of(rs, lt);
        if (n) n++;
    } else if (s == OSK_CG_S_WAR_PAINT_COLOR || s == OSK_CG_S_DIRT_COLOR || s == OSK_CG_S_COMPLEXION_COLOR) {
        u32 which = s == OSK_CG_S_WAR_PAINT_COLOR ? OSK_CG_S_WAR_PAINT : s == OSK_CG_S_DIRT_COLOR ? OSK_CG_S_DIRT : OSK_CG_S_COMPLEXION;
        layer_type_of(which, &cs);
        int ty = which == OSK_CG_S_WAR_PAINT ? OSK_CG_TINT_WAR_PAINT : which == OSK_CG_S_DIRT ? OSK_CG_TINT_DIRT : OSK_CG_TINT_NONE;
        int t = l->v[which] > 0 ? tint_nth(rs, ty, (u32)l->v[which] - 1) : -1;
        n = t >= 0 ? G.tints[t].presets_count : 0;
    }
    /* AGE (face texture sets) and FACIAL_HAIR_COLOR (follows the hair colour) are not offered */
    if (n) {
        o->kind = OSK_CG_SK_LIST;
        o->min = 0;
        o->max = (s16)(n - 1);
    }
}

int osk_cg_look_valid(const OskCgLook *l) { return l && l->race && G.ix && osk_cg_race_find(l->race) >= 0; }

static void set_tint_defaults(OskCgLook *l, const OskCgRaceSex *rs) {
    for (u32 s = 0; s < OSK_CG_S_COUNT; s++) {
        int tt = tint_type_of(s);
        if (tt < 0) continue;
        int t = tint_nth(rs, tt, 0);
        l->v[s] = t >= 0 ? (s16)tint_default(&G.tints[t]) : 0;
    }
    l->v[OSK_CG_S_WAR_PAINT] = l->v[OSK_CG_S_DIRT] = l->v[OSK_CG_S_COMPLEXION] = 0;
    l->v[OSK_CG_S_WAR_PAINT_COLOR] = l->v[OSK_CG_S_DIRT_COLOR] = l->v[OSK_CG_S_COMPLEXION_COLOR] = 0;
}

void osk_cg_look_default(OskCgLook *l, u32 race_index, int female) {
    char name[OSK_CG_NAME_LEN];
    memcpy(name, l->name, sizeof name);
    memset(l, 0, sizeof *l);
    memcpy(l->name, name, sizeof name);
    const OskCgRace *r = osk_cg_race(race_index);
    if (!r) return;
    l->race = r->form;
    l->female = (u8)(female ? 1 : 0);
    l->v[OSK_CG_S_SEX] = l->female;
    l->v[OSK_CG_S_WEIGHT] = 50;
    const OskCgRaceSex *rs = &r->sex[l->female];
    /* default head parts (RACE HEAD) select the list entries */
    for (u32 i = 0; i < rs->parts_count; i++) {
        const OskCgPart *p = osk_cg_part_find(lst(rs->parts_first + i));
        if (!p) continue;
        for (u32 s = 0; s < OSK_CG_S_COUNT; s++) {
            int none, pt = part_type_of(s, &none);
            if (pt == p->type) {
                int k = part_index(l, pt, p->form);
                if (k >= 0) l->v[s] = (s16)(k + none);
            }
        }
    }
    set_tint_defaults(l, rs);
    if (rs->presets_count) osk_cg_look_preset(l, 0);
}

void osk_cg_look_preset(OskCgLook *l, u32 k) {
    const OskCgRaceSex *rs = rsex(l);
    if (!rs || k >= rs->presets_count) return;
    u32 pi = lst(rs->presets_first + k);
    if (pi >= G.ix->preset_count) return;
    const OskCgPreset *p = &G.presets[pi];
    l->v[OSK_CG_S_PRESETS] = (s16)k;
    for (u32 s = OSK_CG_S_NOSE_LENGTH; s <= OSK_CG_S_EYE_DEPTH; s++) l->v[s] = 0;
    for (u32 i = 0; i < OSK_CG_FACE_MORPHS; i++) {
        if (kNam9Slider[i] < 0) continue;
        f32 v = p->morph[i] * (f32)kNam9Sign[i] * 100.f;
        l->v[kNam9Slider[i]] = (s16)(v > 100.f ? 100 : v < -100.f ? -100 : (int)lrintf(v));
    }
    /* NAMA: nose, unknown, eyes, mouth type presets (0xFFFFFFFF = none) */
    l->v[OSK_CG_S_NOSE_TYPE] = p->face_parts[0] < 64 ? (s16)p->face_parts[0] : 0;
    l->v[OSK_CG_S_EYE_SHAPE] = p->face_parts[2] < 64 ? (s16)p->face_parts[2] : 0;
    l->v[OSK_CG_S_MOUTH_SHAPE] = p->face_parts[3] < 64 ? (s16)p->face_parts[3] : 0;
    if (p->weight >= 0.f && p->weight <= 100.f) l->v[OSK_CG_S_WEIGHT] = (s16)lrintf(p->weight);
    for (u32 i = 0; i < p->parts_count; i++) {
        const OskCgPart *hp = osk_cg_part_find(lst(p->parts_first + i));
        if (!hp) continue;
        for (u32 s = 0; s < OSK_CG_S_COUNT; s++) {
            int none, pt = part_type_of(s, &none);
            if (pt == hp->type) {
                int kk = part_index(l, pt, hp->form);
                if (kk >= 0) l->v[s] = (s16)(kk + none);
            }
        }
    }
    if (p->hair_color)
        for (u32 i = 0; i < rs->hair_count; i++)
            if (lst(rs->hair_first + i) == p->hair_color - 1) l->v[OSK_CG_S_HAIR_COLOR] = (s16)i;
    set_tint_defaults(l, rs);
    /* NPC tint layers (TINI, rgba, value, TIAS): nearest preset colour per layer */
    for (u32 i = 0; i < p->tints_count; i++) {
        u32 tini = lst(p->tints_first + i * 4), rgba = lst(p->tints_first + i * 4 + 1);
        f32 val;
        u32 vb = lst(p->tints_first + i * 4 + 2);
        memcpy(&val, &vb, 4);
        for (u32 t = rs->tints_first; t < rs->tints_first + rs->tints_count && t < G.ix->tint_count; t++) {
            const OskCgTint *ti = &G.tints[t];
            if (ti->index != tini) continue;
            u32 best = 0, bd = 0xFFFFFFFFu;
            for (u32 q = 0; q < ti->presets_count; q++) {
                const OskCgColor *c = color_at(lst(ti->presets_first + q * 3));
                if (!c) continue;
                u32 d = 0;
                for (int ch = 0; ch < 3; ch++) {
                    int a = (int)((c->rgba >> (8 * ch)) & 255), b = (int)((rgba >> (8 * ch)) & 255);
                    d += (u32)((a - b) * (a - b));
                }
                if (d < bd) bd = d, best = q;
            }
            for (u32 s = 0; s < OSK_CG_S_COUNT; s++) {
                u32 cs;
                int lt = layer_type_of(s, &cs);
                if (tint_type_of(s) == ti->type && tint_nth(rs, ti->type, 0) == (int)t) l->v[s] = (s16)best;
                if (lt == ti->type && val > 0.01f)
                    for (u32 k2 = 0; tint_nth(rs, lt, k2) >= 0; k2++)
                        if (tint_nth(rs, lt, k2) == (int)t) l->v[s] = (s16)(k2 + 1), l->v[cs] = (s16)best;
            }
        }
    }
}

int osk_cg_look_set(OskCgLook *l, u32 s, int value) {
    if (s >= OSK_CG_S_COUNT) return 0;
    OskCgSlider si;
    osk_cg_slider_info(l, s, &si);
    if (si.kind == OSK_CG_SK_NONE) return 0;
    if (value < si.min) value = si.min;
    if (value > si.max) value = si.max;
    if (l->v[s] == value) return 0;
    if (s == OSK_CG_S_SEX) {
        int r = osk_cg_race_find(l->race);
        osk_cg_look_default(l, r < 0 ? 0 : (u32)r, value);
        return 1;
    }
    if (s == OSK_CG_S_PRESETS) {
        osk_cg_look_preset(l, (u32)value);
        return 1;
    }
    l->v[s] = (s16)value;
    if (s == OSK_CG_S_WAR_PAINT) l->v[OSK_CG_S_WAR_PAINT_COLOR] = 0;
    if (s == OSK_CG_S_DIRT) l->v[OSK_CG_S_DIRT_COLOR] = 0;
    if (s == OSK_CG_S_COMPLEXION) l->v[OSK_CG_S_COMPLEXION_COLOR] = 0;
    return 1;
}

void osk_cg_slider_value_text(const OskCgLook *l, u32 s, char *buf, u32 n) {
    if (!n) return;
    buf[0] = 0;
    const OskCgRaceSex *rs = rsex(l);
    if (!rs || s >= OSK_CG_S_COUNT) return;
    if (s == OSK_CG_S_SEX) {
        snprintf(buf, n, "%s", osk_cg_label(l->female ? OSK_CG_LABEL_FEMALE : OSK_CG_LABEL_MALE));
        return;
    }
    int none, pt = part_type_of(s, &none);
    if (pt >= 0 && l->v[s] >= none) {
        const OskCgPart *p = part_nth(l, pt, (u32)(l->v[s] - none));
        if (p) snprintf(buf, n, "%s", *osk_cg_str(p->name) ? osk_cg_str(p->name) : osk_cg_str(p->edid));
        return;
    }
    if (s == OSK_CG_S_HAIR_COLOR && (u32)l->v[s] < rs->hair_count) {
        const OskCgColor *c = color_at(lst(rs->hair_first + (u32)l->v[s]));
        if (c) snprintf(buf, n, "%s", osk_cg_str(c->name));
    }
}

/* ------------------------------------------------------------------ mesh build */
typedef struct Weights {
    const char *name[OSK_CG_S_MORPH_COUNT * 2 + 8];
    f32 w[OSK_CG_S_MORPH_COUNT * 2 + 8];
    u32 n;
} Weights;

static void weights_for(const OskCgLook *l, const OskCgRace *r, Weights *W, char types[3][24]) {
    W->n = 0;
    W->name[W->n] = osk_cg_str(r->edid), W->w[W->n++] = 1.f; /* race morph ("NordRace") */
    for (u32 i = 0; i < OSK_CG_S_MORPH_COUNT; i++) {
        f32 v = l->v[OSK_CG_S_MORPH_FIRST + i] / 100.f;
        if (v > 0.f) W->name[W->n] = kMorph[i][0], W->w[W->n++] = v;
        else if (v < 0.f) W->name[W->n] = kMorph[i][1], W->w[W->n++] = -v;
    }
    snprintf(types[0], 24, "NoseType%d", (int)l->v[OSK_CG_S_NOSE_TYPE]);
    snprintf(types[1], 24, "EyesType%d", (int)l->v[OSK_CG_S_EYE_SHAPE]);
    snprintf(types[2], 24, "LipType%d", (int)l->v[OSK_CG_S_MOUTH_SHAPE]);
    const s16 tv[3] = {l->v[OSK_CG_S_NOSE_TYPE], l->v[OSK_CG_S_EYE_SHAPE], l->v[OSK_CG_S_MOUTH_SHAPE]};
    for (int t = 0; t < 3; t++) /* 0 = the base shape */
        if (tv[t] > 0) W->name[W->n] = types[t], W->w[W->n++] = 1.f;
}

static const OskCgMorph *morph_find(const OskCgMorph *m, u32 n, const char *name) {
    u32 lo = 0, hi = n;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        int c = strncmp(m[mid].name, name, OSK_CG_MORPH_NAME);
        if (!c) return &m[mid];
        if (c < 0) lo = mid + 1;
        else hi = mid;
    }
    return NULL;
}


static void color_rgb(u32 rgba, f32 o[3]) {
    for (int c = 0; c < 3; c++) o[c] = (f32)((rgba >> (8 * c)) & 255) / 255.f;
}

/* Tint preset colour + strength of race tint `t`, preset `k`. */
static int tint_preset(int t, u32 k, f32 rgb[3], f32 *val) {
    if (t < 0 || k >= G.tints[t].presets_count) return 0;
    const OskCgTint *ti = &G.tints[t];
    const OskCgColor *c = color_at(lst(ti->presets_first + k * 3));
    if (!c) return 0;
    color_rgb(c->rgba, rgb);
    u32 vb = lst(ti->presets_first + k * 3 + 1);
    memcpy(val, &vb, 4);
    if (!(*val >= 0.f && *val <= 1.f)) *val = 1.f;
    return 1;
}

/* The skin's colour T (c*c + 2*T*c*(1 - c), as FaceGen and the NPCs' QNAM have it): the tone's colour laid over grey by its
 * strength. Applies pale desaturated vampire tint when creature_form == OSK_CG_FORM_VAMPIRE. */
static void skin_tone(const OskCgLook *l, const OskCgRaceSex *rs, f32 out[3]) {
    out[0] = out[1] = out[2] = 0.5f;
    f32 c[3], v;
    if (rs && tint_preset(tint_nth(rs, OSK_CG_TINT_SKIN_TONE, 0), (u32)l->v[OSK_CG_S_SKIN_TONE], c, &v)) {
        for (int k = 0; k < 3; k++) out[k] = 0.5f + (c[k] - 0.5f) * v;
    }
    if (G.creature_form == OSK_CG_FORM_VAMPIRE || G.creature_form == OSK_CG_FORM_VAMPIRE_LORD) {
        const f32 luma = out[0] * 0.299f + out[1] * 0.587f + out[2] * 0.114f;
        for (int k = 0; k < 3; k++) {
            f32 pal = out[k] * 0.55f + luma * 0.45f + 0.08f;
            if (pal > 1.0f) pal = 1.0f;
            out[k] = pal;
        }
    }
}

void osk_cg_set_creature_form(OskCgCreatureForm form) { G.creature_form = form; }
OskCgCreatureForm osk_cg_get_creature_form(void) { return G.creature_form; }

u32 osk_cg_vampire_race_form(u32 base_race_form) {
    switch (base_race_form) {
    case 0x00013740u: return 0x0008883Au; /* Argonian */
    case 0x00013741u: return 0x0008883Cu; /* Breton */
    case 0x00013742u: return 0x0008883Du; /* DarkElf */
    case 0x00013743u: return 0x00088840u; /* HighElf */
    case 0x00013744u: return 0x00088844u; /* Imperial */
    case 0x00013745u: return 0x00088845u; /* Khajiit */
    case 0x00013746u: return 0x00088794u; /* Nord */
    case 0x00013747u: return 0x000A82B9u; /* Orc */
    case 0x00013748u: return 0x00088846u; /* Redguard */
    case 0x00013749u: return 0x00088884u; /* WoodElf */
    default: return base_race_form;
    }
}

u32 osk_cg_base_race_form(u32 race_form) {
    switch (race_form) {
    case 0x0008883Au: return 0x00013740u;
    case 0x0008883Cu: return 0x00013741u;
    case 0x0008883Du: return 0x00013742u;
    case 0x00088840u: return 0x00013743u;
    case 0x00088844u: return 0x00013744u;
    case 0x00088845u: return 0x00013745u;
    case 0x00088794u: return 0x00013746u;
    case 0x000A82B9u: return 0x00013747u;
    case 0x00088846u: return 0x00013748u;
    case 0x00088884u: return 0x00013749u;
    default: return race_form;
    }
}

int osk_cg_compose_tint_state(const OskCgLook *l, OskCgTintLayerState *out) {
    if (!l || !out) return 0;
    memset(out, 0, sizeof *out);
    out->creature_form = (u8)G.creature_form;
    const int is_vamp = (G.creature_form == OSK_CG_FORM_VAMPIRE || G.creature_form == OSK_CG_FORM_VAMPIRE_LORD);
    out->vampire_eyes = (u8)is_vamp;
    out->eye_tint_rgb[0] = is_vamp ? 0.95f : 1.0f;
    out->eye_tint_rgb[1] = is_vamp ? 0.42f : 1.0f;
    out->eye_tint_rgb[2] = is_vamp ? 0.08f : 1.0f;
    const OskCgRaceSex *rs = G.ix ? rsex(l) : NULL;
    skin_tone(l, rs, out->skin_rgb);

    /* Record active warpaint, dirt, complexion, and makeup layers in FaceGen compositing order. */
    static const struct { u32 slider; u32 color_slider; u8 tint_type; u8 is_multi; } k_order[] = {
        {OSK_CG_S_COMPLEXION,       OSK_CG_S_COMPLEXION_COLOR, OSK_CG_TINT_NONE,        1},
        {OSK_CG_S_DIRT,             OSK_CG_S_DIRT_COLOR,       OSK_CG_TINT_DIRT,        1},
        {OSK_CG_S_WAR_PAINT,        OSK_CG_S_WAR_PAINT_COLOR,  OSK_CG_TINT_WAR_PAINT,   1},
        {OSK_CG_S_FOREHEAD_COLOR,   OSK_CG_S_FOREHEAD_COLOR,   OSK_CG_TINT_FOREHEAD,    0},
        {OSK_CG_S_NECK_COLOR,       OSK_CG_S_NECK_COLOR,       OSK_CG_TINT_NECK,        0},
        {OSK_CG_S_NOSE_COLOR,       OSK_CG_S_NOSE_COLOR,       OSK_CG_TINT_NOSE,        0},
        {OSK_CG_S_CHIN_COLOR,       OSK_CG_S_CHIN_COLOR,       OSK_CG_TINT_CHIN,        0},
        {OSK_CG_S_CHEEK_COLOR,      OSK_CG_S_CHEEK_COLOR,      OSK_CG_TINT_CHEEK,       0},
        {OSK_CG_S_CHEEK_COLOR_LOWER,OSK_CG_S_CHEEK_COLOR_LOWER,OSK_CG_TINT_CHEEK_LOWER, 0},
        {OSK_CG_S_LAUGH_LINES,      OSK_CG_S_LAUGH_LINES,      OSK_CG_TINT_FROWN,       0},
        {OSK_CG_S_EYELINER_COLOR,   OSK_CG_S_EYELINER_COLOR,   OSK_CG_TINT_EYELINER,    0},
        {OSK_CG_S_EYE_SHADOW,       OSK_CG_S_EYE_SHADOW,       OSK_CG_TINT_EYE_UPPER,   0},
        {OSK_CG_S_EYE_TINT,         OSK_CG_S_EYE_TINT,         OSK_CG_TINT_EYE_LOWER,   0},
        {OSK_CG_S_LIP_COLOR,        OSK_CG_S_LIP_COLOR,        OSK_CG_TINT_LIP,         0},
    };
    for (u32 i = 0; i < OSK_ARRAY_COUNT(k_order) && out->layer_count < OSK_CG_MAX_TINT_LAYERS; i++) {
        const s16 sv = l->v[k_order[i].slider];
        if (sv <= 0) continue;
        OskCgTintLayer lay;
        memset(&lay, 0, sizeof lay);
        lay.type = k_order[i].tint_type;
        lay.active = 1;
        lay.preset = (u16)l->v[k_order[i].color_slider];
        lay.rgb[0] = lay.rgb[1] = lay.rgb[2] = 0.5f;
        lay.alpha = 0.65f;
        if (rs) {
            int t = k_order[i].is_multi ? tint_nth(rs, k_order[i].tint_type, (u32)(sv - 1))
                                        : tint_nth(rs, k_order[i].tint_type, 0);
            if (t >= 0) {
                f32 c[3], a = 0.f;
                if (tint_preset(t, (u32)lay.preset, c, &a)) {
                    lay.rgb[0] = c[0]; lay.rgb[1] = c[1]; lay.rgb[2] = c[2];
                    lay.alpha = a;
                }
            }
        }
        out->layers[out->layer_count++] = lay;
    }
    return 1;
}

int osk_cg_skin_color(const OskCgLook *l, u8 rgb[3]) {
    const int ri = l && l->race ? osk_cg_race_find(l->race) : -1;
    f32 t[3];
    if (ri < 0) return 0;
    skin_tone(l, &G.races[ri].sex[l->female], t);
    for (int k = 0; k < 3; k++) rgb[k] = (u8)(t[k] * 255.f + 0.5f);
    return 1;
}

/* Per-vertex face tint: every chosen layer is laid over the skin tone by its mask there, as FaceGen mixes its tint
 * texture. The face is drawn with the tone itself (osk_cg_skin_color), so a vertex keeps what the layers change of it
 * (of a mid colour, 0.5: the formula's 0.5 * (0.5 + T)). */
static void face_tints(const OskCgLook *l, const OskCgRaceSex *rs, u32 nv, f32 *col) {
    f32 base[3];
    skin_tone(l, rs, base);
    for (u32 i = 0; i < nv; i++) memcpy(&col[i * 3], base, sizeof base);
    const OskCgRace *r = &G.races[osk_cg_race_find(l->race)];
    u32 n = 0;
    u8 *m = (u8 *)read_key(osk_cg_tint_key(r->form, l->female), &n);
    if (!m) goto done;
    const OskCgTintSamples *ts = (const OskCgTintSamples *)m;
    if (n < sizeof *ts || ts->magic != OSK_CG_TINTS_MAGIC || ts->vertex_count != nv ||
        sizeof *ts + (u64)ts->tint_count * nv > n || ts->tint_count != rs->tints_count) {
        goto done;
    }
    const u8 *mask = m + sizeof *ts;
    for (u32 ti = 0; ti < ts->tint_count; ti++) {
        int t = (int)(rs->tints_first + ti);
        int type = G.tints[t].type;
        u32 k = 0;
        int on = 0;
        if (type == OSK_CG_TINT_SKIN_TONE) continue;
        for (u32 s = 0; s < OSK_CG_S_COUNT && !on; s++)
            if (tint_type_of(s) == type && tint_nth(rs, type, 0) == t) k = (u32)l->v[s], on = 1;
        for (u32 s = 0; s < OSK_CG_S_COUNT && !on; s++) {
            u32 cs;
            int lt = layer_type_of(s, &cs);
            if (lt == type && l->v[s] > 0 && tint_nth(rs, lt, (u32)l->v[s] - 1) == t) k = (u32)l->v[cs], on = 1;
        }
        f32 c[3], v;
        if (!on || !tint_preset(t, k, c, &v) || v <= 0.f) continue;
        for (u32 i = 0; i < nv; i++) {
            f32 a = mask[(size_t)ti * nv + i] / 255.f * v;
            if (a <= 0.f) continue;
            for (int ch = 0; ch < 3; ch++) col[i * 3 + ch] += (c[ch] - col[i * 3 + ch]) * a;
        }
    }
done:
    free(m);
    for (u32 i = 0; i < nv * 3u; i++) col[i] = (0.5f + col[i]) / (0.5f + base[i % 3u]);
}

static void requantise(OskMeshHeader *h, u8 *vtx, const f32 *pos) {
    f32 mn[3] = {1e30f, 1e30f, 1e30f}, mx[3] = {-1e30f, -1e30f, -1e30f};
    for (u32 i = 0; i < h->vertex_count; i++)
        for (int a = 0; a < 3; a++) {
            if (pos[i * 3 + a] < mn[a]) mn[a] = pos[i * 3 + a];
            if (pos[i * 3 + a] > mx[a]) mx[a] = pos[i * 3 + a];
        }
    f32 r2 = 0.f, c[3];
    for (int a = 0; a < 3; a++) {
        c[a] = (mn[a] + mx[a]) * 0.5f;
        f32 half = (mx[a] - mn[a]) * 0.5f;
        h->pos_bias[a] = c[a];
        h->pos_scale[a] = half > 1e-6f ? half / 32767.f : 1e-6f;
        h->bounds_min[a] = mn[a];
        h->bounds_max[a] = mx[a];
    }
    for (u32 i = 0; i < h->vertex_count; i++) {
        s16 *q = (s16 *)(vtx + (size_t)i * h->vertex_stride);
        f32 d2 = 0.f;
        for (int a = 0; a < 3; a++) {
            f32 v = (pos[i * 3 + a] - h->pos_bias[a]) / h->pos_scale[a];
            q[a] = (s16)(v > 32767.f ? 32767 : v < -32767.f ? -32767 : (int)lrintf(v));
            d2 += (pos[i * 3 + a] - c[a]) * (pos[i * 3 + a] - c[a]);
        }
        if (d2 > r2) r2 = d2;
    }
    h->sphere[0] = c[0], h->sphere[1] = c[1], h->sphere[2] = c[2], h->sphere[3] = sqrtf(r2);
}

static int mesh_ok(const u8 *p, u32 n) {
    const OskMeshHeader *h = (const OskMeshHeader *)p;
    return n >= sizeof *h && h->magic == OSK_MESH_MAGIC && h->vertex_format == OSK_VF_SKINNED && h->vertex_stride == 32 &&
           (u64)h->vertex_offset + (u64)h->vertex_count * 32u <= n &&
           (u64)h->material_offset + (u64)h->material_count * sizeof(OskMaterial) <= n;
}

static void positions(const OskMeshHeader *h, const u8 *vtx, f32 *pos) {
    for (u32 i = 0; i < h->vertex_count; i++) {
        const s16 *q = (const s16 *)(vtx + (size_t)i * 32u);
        for (int a = 0; a < 3; a++) pos[i * 3 + a] = q[a] * h->pos_scale[a] + h->pos_bias[a];
    }
}

static void write_colors(u8 *vtx, u32 nv, const f32 *col3, const f32 *uniform) {
    for (u32 i = 0; i < nv; i++) {
        u8 *c = vtx + (size_t)i * 32u + 16u;
        const f32 *s = col3 ? &col3[i * 3] : uniform;
        for (int k = 0; k < 3; k++) {
            f32 v = s[k] * 255.f;
            c[k] = (u8)(v > 255.f ? 255 : v < 0.f ? 0 : (int)lrintf(v));
        }
    }
}

void *osk_cg_build_part(const OskCgLook *l, const OskCgPart *part, u32 *size, u32 *applied) {
    *size = 0;
    if (applied) *applied = 0;
    int ri = osk_cg_race_find(l->race);
    if (ri < 0 || !part || !(part->flags & OSK_CG_HPF_HAS_MESH)) return NULL;
    const OskCgRace *r = &G.races[ri];
    const OskCgRaceSex *rs = &r->sex[l->female];
    u32 n = 0;
    u8 *m = (u8 *)read_key(osk_cg_mesh_key(part->model_id), &n);
    if (!m || !mesh_ok(m, n)) {
        free(m);
        return NULL;
    }
    OskMeshHeader *h = (OskMeshHeader *)m;
    u8 *vtx = m + h->vertex_offset;
    u32 nv = h->vertex_count;
    f32 *pos = (f32 *)malloc(sizeof(f32) * 3u * nv * 2u);
    if (!pos) {
        free(m);
        return NULL;
    }
    f32 *col = pos + 3u * nv;
    positions(h, vtx, pos);
    /* morphs */
    u32 mn = 0;
    u8 *mp = (u8 *)read_key(osk_cg_morph_key(part->model_id), &mn);
    const OskCgMorphHeader *mh = (const OskCgMorphHeader *)mp;
    if (mp && mn >= sizeof *mh && mh->magic == OSK_CG_MORPH_MAGIC && mh->out_vertex_count == nv &&
        (u64)mh->remap_off + 2ull * nv <= mn && (u64)mh->morphs_off + mh->morph_count * sizeof(OskCgMorph) <= mn &&
        (u64)mh->deltas_off + (u64)mh->delta_count * sizeof(OskCgDelta) <= mn) {
        const u16 *remap = (const u16 *)(mp + mh->remap_off);
        const OskCgMorph *mo = (const OskCgMorph *)(mp + mh->morphs_off);
        const OskCgDelta *dl = (const OskCgDelta *)(mp + mh->deltas_off);
        /* source-space offsets accumulated per .tri vertex, then gathered per OSKM vertex */
        f32 *acc = (f32 *)calloc((size_t)mh->src_vertex_count * 3u + 3u, sizeof(f32));
        Weights W;
        char types[3][24];
        weights_for(l, r, &W, types);
        for (u32 i = 0; acc && i < W.n; i++) {
            const OskCgMorph *mm = morph_find(mo, mh->morph_count, W.name[i]);
            if (!mm || (u64)mm->first_delta + mm->delta_count > mh->delta_count) continue;
            f32 k = mm->scale * W.w[i];
            for (u32 d = 0; d < mm->delta_count; d++) {
                const OskCgDelta *dd = &dl[mm->first_delta + d];
                if (dd->vertex >= mh->src_vertex_count) continue;
                f32 *a = &acc[(size_t)dd->vertex * 3u];
                a[0] += dd->d[0] * k, a[1] += dd->d[1] * k, a[2] += dd->d[2] * k;
            }
            if (applied) (*applied)++;
        }
        for (u32 i = 0; acc && i < nv; i++) {
            u16 s = remap[i];
            if (s == 0xFFFFu || s >= mh->src_vertex_count) continue;
            pos[i * 3] += acc[s * 3], pos[i * 3 + 1] += acc[s * 3 + 1], pos[i * 3 + 2] += acc[s * 3 + 2];
        }
        free(acc);
        requantise(h, vtx, pos);
    }
    free(mp);
    /* colours */
    const OskMaterial *cls = (const OskMaterial *)(m + h->material_offset);
    if (part->type == OSK_CG_HP_HAIR || part->type == OSK_CG_HP_FACIAL_HAIR || part->type == OSK_CG_HP_BROWS ||
        (h->material_count && cls->shader_class == OSK_SHADER_HAIR)) { /* a hairline is a part of no kind */
        f32 hc[3] = {1.f, 1.f, 1.f};
        u32 hc_idx = (u32)l->v[OSK_CG_S_HAIR_COLOR];
        if (part->type == OSK_CG_HP_FACIAL_HAIR && l->v[OSK_CG_S_FACIAL_HAIR_COLOR] > 0)
            hc_idx = (u32)(l->v[OSK_CG_S_FACIAL_HAIR_COLOR] - 1);
        const OskCgColor *c = hc_idx < rs->hair_count ? color_at(lst(rs->hair_first + hc_idx)) : NULL;
        if (c) color_rgb(c->rgba, hc);
        /* T-CHARS: HAIR-class materials (osk/mesh.h [v1.6]) take the colour as their hair tint (2 * CLFM colour, the
         * value FaceGen writes into NPC hair NIFs) and keep the vertex colours, which are the tint mask; anything else
         * (pre-v1.6 paks) gets it multiplied in through the vertex colours as before. */
        OskMaterial *hm = (OskMaterial *)(m + h->material_offset);
        int tinted = 0;
        for (u32 i = 0; i < h->material_count; i++) {
            if (hm[i].shader_class != OSK_SHADER_HAIR || !(hm[i].effect_lighting | hm[i].sky_object | hm[i].sky_layer)) continue;
            u8 *t[3] = {&hm[i].effect_lighting, &hm[i].sky_object, &hm[i].sky_layer};
            for (int k = 0; k < 3; k++) {
                f32 v = hc[k] * 256.f + 0.5f;
                *t[k] = (u8)(v > 255.f ? 255.f : v < 1.f ? 1.f : v);
            }
            tinted = 1;
        }
        if (!tinted) write_colors(vtx, nv, NULL, hc);
    } else if (part->form == rs->face_part) {
        face_tints(l, rs, nv, col);
        write_colors(vtx, nv, col, NULL);
        OskMaterial *fm = (OskMaterial *)(m + h->material_offset); /* takes the skin's colour like the body */
        for (u32 i = 0; i < h->material_count; i++) fm[i].shader_class = OSK_SHADER_SKIN;
    }
    /* TNAM texture set: the race's skin textures for the face */
    if (part->diffuse_key) {
        OskMaterial *mat = (OskMaterial *)(m + h->material_offset);
        for (u32 i = 0; i < h->material_count; i++) {
            mat[i].diffuse_key = part->diffuse_key;
            if (part->normal_key) mat[i].normal_key = part->normal_key;
        }
    }
    free(pos);
    *size = n;
    return m;
}

/* A race skin's entry (osk/chargen.h): its model, slots and own textures. */
typedef struct SkinEnt {
    char path[160];
    u32 slots;
    u64 tex[3]; /* diffuse, normal, subsurface + specular; 0 = the model's */
} SkinEnt;
static int skin_entry(u32 str, SkinEnt *e) {
    char s[640];
    memset(e, 0, sizeof *e);
    snprintf(s, sizeof s, "%s", osk_cg_str(str));
    char *f[5] = {s};
    u32 n = 1;
    for (char *c = s; *c && n < 5; c++)
        if (*c == '\t') *c = 0, f[n++] = c + 1;
    snprintf(e->path, sizeof e->path, "%s", f[0]);
    if (n > 1) e->slots = (u32)strtoul(f[1], NULL, 16);
    else e->slots = strstr(s, "hands") ? 0x8u : strstr(s, "feet") ? 0x80u : strstr(s, "body") ? 0x4u : 0u;
    for (u32 i = 2; i < n; i++) e->tex[i - 2] = *f[i] ? osk_path_key(f[i]) : 0;
    return s[0] != 0;
}

static int skin_dress(OskMaterial *m, const SkinEnt *e) {
    if (!e->tex[0] || !e->tex[1]) return 0;
    m->diffuse_key = e->tex[0];
    if (m->flags & OSK_MAT_MODEL_SPACE_NORMALS) m->normal_key = e->tex[1]; /* the races' are; some sleeves' are not */
    if (m->flags & OSK_MAT_SUBSURFACE) m->env_mask_key = e->tex[2] ? e->tex[2] : m->env_mask_key;
    return 1;
}

/* Which bare skin (body 0x4, hands 0x8) a worn mesh's SKIN material shows, by its diffuse texture: the human body /
 * hands textures the clothes are made on, or any race's own skin texture of that slot. Issue 4: the beast races' 1st-person
 * hands are one model (1stperson*handsargonian) with the Argonian hands texture; matched only against the human
 * textures, a Khajiit kept the Argonian scales. 0 = none (the material is left as it is). */
static u32 skin_slot_of(u64 diffuse) {
    static const char *const part[4] = {"malebody_1", "femalebody_1", "malehands_1", "femalehands_1"};
    for (u32 k = 0; k < 4; k++) {
        char tp[96];
        snprintf(tp, sizeof tp, "textures/actors/character/%s/%s.dds", k & 1 ? "female" : "male", part[k]);
        if (diffuse == osk_path_key(tp)) return k < 2 ? 0x4u : 0x8u;
    }
    for (u32 r = 0; diffuse && G.ix && r < G.ix->race_count; r++)
        for (u32 sx = 0; sx < 2; sx++) {
            const OskCgRaceSex *rs = &G.races[r].sex[sx];
            for (u32 k = 0; k < rs->skin_count; k++) {
                SkinEnt e;
                if (skin_entry(lst(rs->skin_first + k), &e) && e.tex[0] == diffuse && (e.slots & 0xCu))
                    return e.slots & 0x4u ? 0x4u : 0x8u;
            }
        }
    return 0;
}

/* Race skin (`e`) or worn mesh (`e` NULL): weight blend between the _0 and _1 variants, and the race's own skin where the
 * mesh has bare arms or legs of the one that clothes are made on. NULL: nothing of it changes. */
static void *build_skin(const OskCgLook *l, const char *path1, const SkinEnt *e, u32 *size, u64 *src_key) {
    *size = 0;
    char p0[256];
    snprintf(p0, sizeof p0, "%s", path1);
    size_t len = strlen(p0);
    int has_w = len > 6 && !strcmp(p0 + len - 6, "_1.nif");
    if (has_w) p0[len - 5] = '0';
    f32 w = l->v[OSK_CG_S_WEIGHT] / 100.f;
    u64 k1 = osk_path_key(path1), k0 = has_w ? osk_path_key(p0) : 0;
    u32 n1 = 0, n0 = 0;
    u8 *m1 = (u8 *)read_key(k1, &n1);
    if (!m1 || !mesh_ok(m1, n1)) {
        free(m1);
        return NULL;
    }
    *src_key = k1;
    int changed = e != NULL;
    OskMeshHeader *h = (OskMeshHeader *)m1;
    u8 *vtx = m1 + h->vertex_offset;
    u32 nv = h->vertex_count;
    u8 *m0 = k0 && w < 0.995f ? (u8 *)read_key(k0, &n0) : NULL;
    f32 *pos = m0 ? (f32 *)malloc(sizeof(f32) * 6u * nv) : NULL;
    if (pos && mesh_ok(m0, n0) && ((OskMeshHeader *)m0)->vertex_count == nv) {
        positions(h, vtx, pos);
        positions((const OskMeshHeader *)m0, m0 + ((OskMeshHeader *)m0)->vertex_offset, pos + 3u * nv);
        for (u32 i = 0; i < 3u * nv; i++) pos[i] = pos[3u * nv + i] + (pos[i] - pos[3u * nv + i]) * w;
        requantise(h, vtx, pos);
        changed = 1;
    }
    free(m0);
    free(pos);
    OskMaterial *mat = (OskMaterial *)(m1 + h->material_offset);
    for (u32 i = 0; i < h->material_count; i++) {
        if (mat[i].shader_class != OSK_SHADER_SKIN) continue; /* (the bodies' underwear has its own texture: the skin's on it was issue #16's black spots) */
        if (e) { skin_dress(&mat[i], e); continue; }
        u32 slot = skin_slot_of(mat[i].diffuse_key);
        const OskCgRaceSex *rs = rsex(l);
        SkinEnt s;
        for (u32 k = 0; slot && k < rs->skin_count; k++)
            if (skin_entry(lst(rs->skin_first + k), &s) && (s.slots & slot)) {
                changed |= skin_dress(&mat[i], &s);
                break;
            }
    }
    if (!changed) {
        free(m1);
        return NULL;
    }
    *size = n1;
    return m1;
}

u64 osk_cg_worn(const OskCgLook *l, const char *path, u64 *src, OskResMesh *res) {
    u32 sz = 0;
    void *m = l && l->race && osk_cg_race_find(l->race) >= 0 ? build_skin(l, path, NULL, &sz, src) : NULL;
    if (!m) return 0;
    const u64 key = osk_synth_key(OSK_ASSET_MESH, OSK_FOURCC('C', 'G', 'B', 'L'), ++G.build_serial, 0xFFu);
    *res = osk_res_mesh_from_memory(key, m, sz, 1e6f);
    free(m);
    return *res ? key : 0;
}

u64 osk_cg_worn_from_mem(const OskCgLook *l, u64 k1, const void *m1_in, u32 n1, const void *m0, u32 n0, u64 *src, OskResMesh *res) {
    if (!l || !l->race || osk_cg_race_find(l->race) < 0 || !m1_in || !n1 || !mesh_ok(m1_in, n1)) return 0;
    u8 *m1 = (u8 *)malloc(n1);
    if (!m1) return 0;
    memcpy(m1, m1_in, n1);
    *src = k1;
    f32 w = l->v[OSK_CG_S_WEIGHT] / 100.f;
    int changed = 0;
    OskMeshHeader *h = (OskMeshHeader *)m1;
    u8 *vtx = m1 + h->vertex_offset;
    u32 nv = h->vertex_count;
    if (m0 && w < 0.995f && mesh_ok(m0, n0) && ((const OskMeshHeader *)m0)->vertex_count == nv) {
        f32 *pos = (f32 *)malloc(sizeof(f32) * 6u * nv);
        if (pos) {
            positions(h, vtx, pos);
            positions((const OskMeshHeader *)m0, (const u8 *)m0 + ((const OskMeshHeader *)m0)->vertex_offset, pos + 3u * nv);
            for (u32 i = 0; i < 3u * nv; i++) pos[i] = pos[3u * nv + i] + (pos[i] - pos[3u * nv + i]) * w;
            requantise(h, vtx, pos);
            changed = 1;
            free(pos);
        }
    }
    OskMaterial *mat = (OskMaterial *)(m1 + h->material_offset);
    for (u32 i = 0; i < h->material_count; i++) {
        if (mat[i].shader_class != OSK_SHADER_SKIN) continue;
        u32 slot = skin_slot_of(mat[i].diffuse_key);
        const OskCgRaceSex *rs = rsex(l);
        SkinEnt s;
        for (u32 k = 0; slot && k < rs->skin_count; k++)
            if (skin_entry(lst(rs->skin_first + k), &s) && (s.slots & slot)) {
                changed |= skin_dress(&mat[i], &s);
                break;
            }
    }
    if (!changed) {
        free(m1);
        return 0;
    }
    const u64 key = osk_synth_key(OSK_ASSET_MESH, OSK_FOURCC('C', 'G', 'B', 'L'), ++G.build_serial, 0xFFu);
    *res = osk_res_mesh_from_memory(key, m1, n1, 1e6f);
    free(m1);
    return *res ? key : 0;
}

static int add_part(const OskCgLook *l, const OskCgPart *p, const OskCgPart **list, u32 *biped, u32 *n, int depth, int is_hair) {
    if (!p || *n >= OSK_CG_MAX_MESHES - 4 || depth > 2) return 0;
    for (u32 i = 0; i < *n; i++)
        if (list[i] == p) return 0;
    int hair = is_hair || p->type == OSK_CG_HP_HAIR;
    if (p->flags & OSK_CG_HPF_HAS_MESH) {
        list[*n] = p;
        /* Hair (and its extra hairline) hides under Head (30), Hair (31) or LongHair (41); face/eyes/brows/beard/scars
         * hide only under a full-head closed helmet (Head, slot 30). */
        biped[*n] = hair ? (0x1u | 0x2u | 0x800u) : 0x1u;
        (*n)++;
    }
    for (u32 i = 0; i < p->extra_count; i++)
        add_part(l, osk_cg_part_find(lst(p->extra_first + i)), list, biped, n, depth + 1, hair);
    return 1;
}

void osk_cg_built_release(OskCgBuilt *b) {
    for (u32 i = 0; i < b->count; i++)
        if (b->res[i]) osk_res_release(b->res[i]);
    memset(b, 0, sizeof *b);
}

/* The head parts of a look, in the order they are built. */
static u32 look_parts(const OskCgLook *l, const OskCgRaceSex *rs, const OskCgPart **parts, u32 *part_biped) {
    u32 np = 0;
    add_part(l, osk_cg_part_find(rs->face_part), parts, part_biped, &np, 0, 0);
    /* race defaults whose type has no slider (mouth, misc), then the slider selections */
    for (u32 i = 0; i < rs->parts_count; i++) {
        const OskCgPart *p = osk_cg_part_find(lst(rs->parts_first + i));
        if (p && (p->type == OSK_CG_HP_MISC || p->type == OSK_CG_HP_FACE)) add_part(l, p, parts, part_biped, &np, 0, 0);
    }
    for (u32 s = 0; s < OSK_CG_S_COUNT; s++) {
        int none, pt = part_type_of(s, &none);
        if (pt < 0 || l->v[s] < none) continue;
        add_part(l, part_nth(l, pt, (u32)(l->v[s] - none)), parts, part_biped, &np, 0, 0);
    }
    return np;
}

int osk_cg_prefetch(const OskCgLook *l) {
    const int ri = l ? osk_cg_race_find(l->race) : -1;
    if (ri < 0 || !osk_stream_initialized()) return 1;
    const OskCgRace *r = &G.races[ri];
    const OskCgRaceSex *rs = &r->sex[l->female];
    const OskCgPart *parts[OSK_CG_MAX_MESHES];
    u32 biped[OSK_CG_MAX_MESHES];
    const u32 np = look_parts(l, rs, parts, biped);
    R.use++;
    int ready = ahead_want(osk_cg_tint_key(r->form, l->female));
    for (u32 i = 0; i < np; i++) {
        ready &= ahead_want(osk_cg_mesh_key(parts[i]->model_id));
        ready &= ahead_want(osk_cg_morph_key(parts[i]->model_id));
    }
    for (u32 i = 0; i < rs->skin_count; i++) {
        SkinEnt e;
        if (!skin_entry(lst(rs->skin_first + i), &e)) continue;
        ready &= ahead_want(osk_path_key(e.path));
        const size_t len = strlen(e.path);
        if (len <= 6 || strcmp(e.path + len - 6, "_1.nif")) continue;
        e.path[len - 5] = '0';
        ready &= ahead_want(osk_path_key(e.path));
    }
    return ready;
}

u32 osk_cg_build(const OskCgLook *l, OskCgBuilt *out) {
    osk_cg_built_release(out);
    int ri = osk_cg_race_find(l->race);
    if (ri < 0) return 0;
    const OskCgRaceSex *rs = &G.races[ri].sex[l->female];
    u64 t0 = osk_time_us();
    const OskCgPart *parts[OSK_CG_MAX_MESHES];
    u32 part_biped[OSK_CG_MAX_MESHES];
    const u32 np = look_parts(l, rs, parts, part_biped);
    G.build_serial++;
    u32 morph_us = 0, up_us = 0;
    for (u32 i = 0; i < np && out->count < OSK_CG_MAX_MESHES; i++) {
        u64 a = osk_time_us();
        u32 sz = 0, ap = 0;
        void *m = osk_cg_build_part(l, parts[i], &sz, &ap);
        u64 b = osk_time_us();
        morph_us += (u32)(b - a);
        if (!m) continue;
        u64 key = osk_synth_key(OSK_ASSET_MESH, OSK_FOURCC('C', 'G', 'B', 'L'), G.build_serial, out->count);
        OskResMesh res = osk_res_mesh_from_memory(key, m, sz, 1e6f);
        up_us += (u32)(osk_time_us() - b);
        out->vertices += ((const OskMeshHeader *)m)->vertex_count;
        free(m);
        if (!res) continue;
        out->key[out->count] = key;
        out->src_key[out->count] = osk_cg_mesh_key(parts[i]->model_id);
        out->res[out->count] = res;
        out->body_part[out->count] = 0;
        out->biped[out->count] = part_biped[i];
        out->bytes += sz;
        out->morphs_applied += ap;
        out->count++;
    }
    for (u32 i = 0; i < rs->skin_count && out->count < OSK_CG_MAX_MESHES; i++) {
        SkinEnt e;
        if (!skin_entry(lst(rs->skin_first + i), &e)) continue;
        u64 a = osk_time_us();
        u32 sz = 0;
        u64 src = 0;
        void *m = build_skin(l, e.path, &e, &sz, &src);
        u64 b = osk_time_us();
        morph_us += (u32)(b - a);
        if (!m) continue;
        u64 key = osk_synth_key(OSK_ASSET_MESH, OSK_FOURCC('C', 'G', 'B', 'L'), G.build_serial, out->count);
        OskResMesh res = osk_res_mesh_from_memory(key, m, sz, 1e6f);
        up_us += (u32)(osk_time_us() - b);
        out->vertices += ((const OskMeshHeader *)m)->vertex_count;
        free(m);
        if (!res) continue;
        out->key[out->count] = key;
        out->src_key[out->count] = src;
        out->res[out->count] = res;
        out->body_part[out->count] = 1;
        out->biped[out->count] = e.slots & 0x4u ? 0x4u : e.slots & 0x488u;
        out->bytes += sz;
        out->count++;
    }
    out->morph_us = morph_us;
    out->upload_us = up_us;
    OSK_LOGI("chargen: built %u meshes (%u verts, %u KB, %u morphs) read+morph %u us, upload %u us, total %u us",
             out->count, out->vertices, out->bytes >> 10, out->morphs_applied, morph_us, up_us,
             (unsigned)(osk_time_us() - t0));
    return out->count;
}

/* ------------------------------------------------------------------ racial stats */
typedef struct RaceRow {
    const char *edid;
    f32 hm, hf, magicka, claws, rfire, rfrost, rmagic, rpoison, rdisease;
    u8 water, night;
    const char *power, *ab[3];
    const char *s10, *s5[5];
} RaceRow;
/* Skyrim.esm RACE DATA exact heights, racial passives, resistances, and unarmed bonuses (aligned with combat.c). */
static const RaceRow kRaces[] = {
    {"HighElfRace", 1.08f, 1.08f, 50.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0, 0, "Highborn", {"Magicka +50", NULL, NULL},
     "Illusion", {"Alteration", "Conjuration", "Destruction", "Enchanting", "Restoration"}},
    {"ArgonianRace", 1.01f, 1.00f, 0.f, 6.f, 0.f, 0.f, 0.f, 0.f, 50.f, 1, 0, "Histskin", {"Waterbreathing", "Resist Disease", NULL},
     "Lockpicking", {"Alteration", "Light Armor", "Pickpocket", "Restoration", "Sneak"}},
    {"WoodElfRace", 0.98f, 1.00f, 0.f, 0.f, 0.f, 0.f, 0.f, 50.f, 50.f, 0, 0, "Command Animal", {"Resist Poison", "Resist Disease", NULL},
     "Archery", {"Alchemy", "Light Armor", "Lockpicking", "Pickpocket", "Sneak"}},
    {"BretonRace", 1.00f, 0.95f, 0.f, 0.f, 0.f, 0.f, 25.f, 0.f, 0.f, 0, 0, "Dragonskin", {"Magic Resistance", NULL, NULL},
     "Conjuration", {"Alchemy", "Alteration", "Illusion", "Restoration", "Speech"}},
    {"DarkElfRace", 1.00f, 1.00f, 0.f, 0.f, 50.f, 0.f, 0.f, 0.f, 0.f, 0, 0, "Ancestor's Wrath", {"Resist Fire", NULL, NULL},
     "Destruction", {"Alchemy", "Alteration", "Illusion", "Light Armor", "Sneak"}},
    {"ImperialRace", 1.00f, 1.00f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0, 0, "Voice of the Emperor", {"Imperial Luck", NULL, NULL},
     "Restoration", {"Block", "Destruction", "Enchanting", "Heavy Armor", "One-Handed"}},
    {"KhajiitRace", 1.00f, 0.95f, 0.f, 15.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0, 1, "Night Eye", {"Claws", NULL, NULL},
     "Sneak", {"Alchemy", "Archery", "Lockpicking", "One-Handed", "Pickpocket"}},
    {"NordRace", 1.03f, 1.03f, 0.f, 0.f, 0.f, 50.f, 0.f, 0.f, 0.f, 0, 0, "Battle Cry", {"Resist Frost", NULL, NULL},
     "Two-Handed", {"Block", "Light Armor", "One-Handed", "Smithing", "Speech"}},
    {"OrcRace", 1.045f, 1.045f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0, 0, "Berserker Rage", {NULL, NULL, NULL},
     "Heavy Armor", {"Block", "Enchanting", "One-Handed", "Smithing", "Two-Handed"}},
    {"RedguardRace", 1.005f, 1.00f, 0.f, 0.f, 0.f, 0.f, 0.f, 50.f, 0.f, 0, 0, "Adrenaline Rush", {"Resist Poison", NULL, NULL},
     "One-Handed", {"Alteration", "Archery", "Block", "Destruction", "Smithing"}},
};
#define CG_BASE_VITAL 100.f    /* health / magicka / stamina at level 1 */
#define CG_UNARMED_DAMAGE 4.f  /* [ASSUMED] hand-to-hand base damage */
#define CG_UNARMED_REACH 96.f  /* [ASSUMED] RACE unarmed reach */

static void race_defaults(OskCgRaceStats *o) {
    memset(o, 0, sizeof *o);
    o->height[0] = o->height[1] = 1.f;
    o->health = o->magicka = o->stamina = CG_BASE_VITAL;
    o->unarmed_damage = CG_UNARMED_DAMAGE;
    o->unarmed_reach = CG_UNARMED_REACH;
    o->spells[0] = "Flames";
    o->spells[1] = "Healing";
}
/* Editor ids compare without case (as the game's do). */
static int prefix_nocase(const char *s, const char *p, size_t n) {
    for (size_t i = 0; i < n; i++) {
        char a = s[i], b = p[i];
        if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
        if (b >= 'A' && b <= 'Z') b = (char)(b + 32);
        if (a != b || !a) return 0;
    }
    return 1;
}
int osk_chargen_race_stats_edid(const char *edid, OskCgRaceStats *o) {
    if (!o) return 0;
    race_defaults(o);
    if (!edid) return 0;
    for (u32 i = 0; i < sizeof kRaces / sizeof kRaces[0]; i++) {
        const RaceRow *r = &kRaces[i];
        const size_t n = strlen(r->edid);
        /* "NordRace", "NordRaceVampire" (and any other suffix of the same race) */
        if (!prefix_nocase(edid, r->edid, n)) continue;
        o->height[0] = r->hm, o->height[1] = r->hf;
        o->magicka_bonus = r->magicka;
        o->magicka = CG_BASE_VITAL + r->magicka;
        o->unarmed_damage = CG_UNARMED_DAMAGE + r->claws;
        o->claws = r->claws > 0.f;
        o->resist_fire = r->rfire, o->resist_frost = r->rfrost, o->resist_magic = r->rmagic;
        o->resist_poison = r->rpoison, o->resist_disease = r->rdisease;
        o->water_breathing = r->water, o->night_eye = r->night;
        o->power = r->power;
        for (int k = 0; k < 3; k++) o->abilities[k] = r->ab[k];
        o->skills[0].skill = r->s10, o->skills[0].bonus = 10;
        for (int k = 0; k < 5; k++) o->skills[1 + k].skill = r->s5[k], o->skills[1 + k].bonus = 5;
        return 1;
    }
    return 0;
}
static const char *fallback_race_edid(u32 form) {
    switch (form) {
    case 0x00013740u: case 0x0008883Au: return "ArgonianRace";
    case 0x00013741u: case 0x0008883Cu: return "BretonRace";
    case 0x00013742u: case 0x0008883Du: return "DarkElfRace";
    case 0x00013743u: case 0x00088840u: return "HighElfRace";
    case 0x00013744u: case 0x00088844u: return "ImperialRace";
    case 0x00013745u: case 0x00088845u: return "KhajiitRace";
    case 0x00013746u: case 0x00088794u: return "NordRace";
    case 0x00013747u: case 0x000A82B9u: return "OrcRace";
    case 0x00013748u: case 0x00088846u: return "RedguardRace";
    case 0x00013749u: case 0x00088884u: return "WoodElfRace";
    default: return NULL;
    }
}

int osk_chargen_race_stats(u32 race_form, OskCgRaceStats *o) {
    const int ri = race_form ? osk_cg_race_find(race_form) : -1;
    const OskCgRace *r = ri >= 0 ? osk_cg_race((u32)ri) : NULL;
    const char *edid = r ? osk_cg_str(r->edid) : fallback_race_edid(race_form);
    return osk_chargen_race_stats_edid(edid, o);
}
