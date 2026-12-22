/* Soundscape table "OSSC" v1 (contract v1; owner Agent H2, adopted 2026-12-08). One payload in soundscape.osk:
 *   key  = OSK_SSC_KEY, type = OSK_ASSET_RECORDS
 * Built by tools/oskc osk-soundscape from MUSC/MUST (music), REGN RDAT type 7 (region sounds + music),
 * WTHR SNAM (weather sounds), CELL XCLR/XCMO (per-cell regions + music), REFR of SOUN/ACTI/MSTT/LIGH with a
 * sound (positional emitters), FSTS/FSTP/IPDS/IPCT/MATT (footsteps by Havok material CRC).
 *
 * Layout: OskSscHeader, then sections addressed by OskSscHeader.sec[OSK_SSC_SEC_*] {offset from payload start,
 * count}. Everything is u32/f32/u64 with natural alignment (the u64 fields are 8-aligned), no pointers.
 * Sound ids are SNDR or SOUN form ids; the runtime resolves them through the sounds.osk descriptor bank
 * (osk_audio_find_desc handles both). Music keys are osk_path_key("music/....xwm"), the music.osk keys.
 *
 * Time-of-day conditions (CTDA GetCurrentTime, function 18) are flattened offline into a 48-bit mask of
 * half-hours (bit h = condition holds at hour h/2 + 0.25). Other condition functions are not evaluated:
 * they count as true and set OSK_SSC_TRK_UNKNOWN_COND / OSK_SSC_RS_UNKNOWN_COND.
 */
#ifndef OSK_SOUNDSCAPE_FORMAT_H
#define OSK_SOUNDSCAPE_FORMAT_H

#include <osk/hash.h>
#include <osk/pak.h>
#include <osk/types.h>

#define OSK_SSC_MAGIC OSK_FOURCC('O', 'S', 'S', 'C')
#define OSK_SSC_VERSION 1
#define OSK_SSC_KEY osk_synth_key(OSK_ASSET_RECORDS, OSK_SSC_MAGIC, 0, 0)
#define OSK_SSC_NONE 0xFFFFFFFFu
#define OSK_SSC_ALL_HOURS 0xFFFFFFFFFFFFull /* 48 bits */

enum {
    OSK_SSC_SEC_MUSIC_TYPES = 0, /* OskSscMusicType[], sorted by form_id */
    OSK_SSC_SEC_TRACKS,          /* OskSscTrack[], sorted by form_id */
    OSK_SSC_SEC_REFS,            /* u32[]: track indices (music types, palettes), region indices (cells) */
    OSK_SSC_SEC_REGIONS,         /* OskSscRegion[], sorted by form_id */
    OSK_SSC_SEC_REGION_SOUNDS,   /* OskSscRegionSound[] */
    OSK_SSC_SEC_WEATHER_SOUNDS,  /* OskSscWeatherSound[], sorted by weather_form_id */
    OSK_SSC_SEC_CELLS,           /* OskSscCell[], sorted by (world, grid_y, grid_x); interiors: world 0, by form_id */
    OSK_SSC_SEC_EMITTERS,        /* OskSscEmitter[] grouped per cell */
    OSK_SSC_SEC_FOOTSTEPS,       /* OskSscFootstep[], sorted by material_crc (0 = default) */
    OSK_SSC_SEC_COUNT
};

typedef struct OskSscSection {
    u32 offset;
    u32 count;
} OskSscSection;

typedef struct OskSscHeader {
    u32 magic;
    u16 version;
    u16 header_size;
    OskSscSection sec[OSK_SSC_SEC_COUNT];
    u32 world_music_type[2]; /* form id and music type index of one world, for exteriors without cell/region music */
    u32 reserved[4];
} OskSscHeader;
OSK_STATIC_ASSERT(sizeof(OskSscHeader) == 8 + 8 * OSK_SSC_SEC_COUNT + 24, "OskSscHeader size");

enum { /* OskSscMusicType.kind (classified from the editor id) */
    OSK_SSC_MUS_OTHER = 0,
    OSK_SSC_MUS_EXPLORE,
    OSK_SSC_MUS_TOWN,
    OSK_SSC_MUS_DUNGEON,
    OSK_SSC_MUS_COMBAT,
    OSK_SSC_MUS_TAVERN,
    OSK_SSC_MUS_SPECIAL, /* discovery, reward, stinger, death, level up: plays once */
    OSK_SSC_MUS_SILENT   /* _NONE */
};

enum { /* OskSscMusicType.flags = MUSC FNAM */
    OSK_SSC_MUSF_PLAYS_ONE = 0x01,
    OSK_SSC_MUSF_ABRUPT = 0x02,
    OSK_SSC_MUSF_CYCLE = 0x04,
    OSK_SSC_MUSF_KEEP_ORDER = 0x08,
    OSK_SSC_MUSF_DUCKS = 0x20
};

typedef struct OskSscMusicType {
    u32 form_id;
    u32 flags;        /* OSK_SSC_MUSF_* */
    u16 priority;     /* PNAM @0 (lower = more important in Skyrim; passed through) */
    u16 ducking_cdb;  /* PNAM @2, 1/100 dB */
    f32 fade;         /* WNAM seconds (0 = engine default) */
    u32 first_track;  /* into REFS: track indices in TNAM order */
    u32 track_count;
    u8 kind;          /* OSK_SSC_MUS_* */
    u8 pad[3];
    char name[28];    /* editor id, truncated, NUL-terminated */
} OskSscMusicType;    /* 56 B */
OSK_STATIC_ASSERT(sizeof(OskSscMusicType) == 56, "OskSscMusicType size");

enum { OSK_SSC_TRK_SINGLE = 0, OSK_SSC_TRK_SILENT = 1, OSK_SSC_TRK_PALETTE = 2 };
enum {
    OSK_SSC_TRK_UNKNOWN_COND = 1u << 0,
    OSK_SSC_TRK_MISSING = 1u << 1,  /* ANAM not in music.osk */
    OSK_SSC_TRK_DRAGON = 1u << 2,   /* only while the player's opponent is a dragon (CTDA 707, ActorTypeDragon) */
    OSK_SSC_TRK_NO_DRAGON = 1u << 3 /* only while it is not */
};

typedef struct OskSscTrack {
    u64 key;          /* music.osk key of ANAM (".wav" in the record -> ".xwm"), 0 for silent/palette */
    u64 hour_mask;    /* OSK_SSC_ALL_HOURS when unconditional */
    u32 form_id;
    u8 type;          /* OSK_SSC_TRK_* */
    u8 flags;         /* OSK_SSC_TRK_* flags */
    u16 pad;
    f32 duration;     /* FLTV: silent length / palette length, 0 = play to end */
    f32 fade_out;     /* DNAM */
    u32 first_child;  /* palettes: into REFS (SNAM order; OSK_SSC_NONE separates the layers that play at once) */
    u32 child_count;
    char name[24];
} OskSscTrack;        /* 64 B */
OSK_STATIC_ASSERT(sizeof(OskSscTrack) == 64, "OskSscTrack size");

typedef struct OskSscRegion {
    u32 form_id;
    u32 world;
    u32 music_type;   /* RDMO as a music type index, OSK_SSC_NONE */
    u32 first_sound;  /* REGION_SOUNDS */
    u32 sound_count;
    u8 priority;      /* RDAT (type 7) priority */
    u8 pad[3];
} OskSscRegion;       /* 24 B */

enum { /* OskSscRegionSound.flags low bits = RDSA flags */
    OSK_SSC_RS_PLEASANT = 1u << 0,
    OSK_SSC_RS_CLOUDY = 1u << 1,
    OSK_SSC_RS_RAINY = 1u << 2,
    OSK_SSC_RS_SNOWY = 1u << 3,
    OSK_SSC_RS_UNKNOWN_COND = 1u << 16
};

typedef struct OskSscRegionSound {
    u64 hour_mask;    /* from the SNDR's GetCurrentTime conditions */
    u32 sound;        /* SNDR/SOUN form id */
    u32 flags;        /* OSK_SSC_RS_* */
    f32 chance;       /* RDSA chance: 1 = continuous bed, < 1 = random one-shot */
    u32 pad;
} OskSscRegionSound;  /* 24 B */

enum { OSK_SSC_WS_DEFAULT = 0, OSK_SSC_WS_PRECIP = 1, OSK_SSC_WS_WIND = 2, OSK_SSC_WS_THUNDER = 3 };

typedef struct OskSscWeatherSound {
    u32 weather_form_id;
    u32 sound;
    u32 type;         /* OSK_SSC_WS_* (WTHR SNAM @4) */
} OskSscWeatherSound; /* 12 B */

enum { /* OskSscCell.flags */
    OSK_SSC_CELL_TOWN = 1u << 0,          /* XLCN location has keyword LocTypeTown or LocTypeCity */
    OSK_SSC_CELL_MUSIC_INFERRED = 1u << 1 /* music_type is that of the location (LCTN NAM1, or a parent's) or the world */
};

typedef struct OskSscCell {
    u32 form_id;
    u32 world;        /* 0 = interior */
    s16 grid_x, grid_y;
    u32 music_type;   /* XCMO, else the location's, else (no region with music, not in world_music_type) the world's; index, OSK_SSC_NONE */
    u32 location;     /* XLCN form id, 0 = none */
    u32 flags;        /* OSK_SSC_CELL_* */
    u32 first_region; /* into REFS (XCLR, only regions with sound data) */
    u32 region_count;
    u32 first_emitter;
    u32 emitter_count;
} OskSscCell;         /* 40 B */
OSK_STATIC_ASSERT(sizeof(OskSscCell) == 40, "OskSscCell size");

enum { /* OskSscEmitter.base_type */
    OSK_SSC_EMIT_SOUN = 0,
    OSK_SSC_EMIT_ACTI = 1,
    OSK_SSC_EMIT_MSTT = 2,
    OSK_SSC_EMIT_LIGH = 3
};

typedef struct OskSscEmitter {
    f32 pos[3];
    u32 sound;        /* SOUN form id (marker) or SNAM of the base */
    u32 ref_form_id;
    u16 base_type;    /* OSK_SSC_EMIT_* */
    u16 flags;        /* bit0 initially disabled */
} OskSscEmitter;      /* 24 B */

typedef struct OskSscFootstep {
    u32 material_crc; /* SkyrimHavokMaterial CRC as in OskColShapeExt material tables; 0 = default */
    u32 walk;         /* SNDR form ids, 0 = none */
    u32 run;
    u32 sneak;
} OskSscFootstep;     /* 16 B */

static inline const void *osk_ssc_section(const void *payload, u32 sec, u32 *count) {
    const OskSscHeader *h = (const OskSscHeader *)payload;
    if (count) *count = h->sec[sec].count;
    return (const u8 *)payload + h->sec[sec].offset;
}

/* ------------------------------------------------------------------ Backwards-compatible extension block ("OSX1")
 * Appended after the v1 sections when present:
 *   OskSscHeader.reserved[0] = byte offset of OskSscExtHeader from payload start (8-byte aligned; 0 in v1 paks)
 *   OskSscHeader.reserved[1] = OSK_SSC_EXT_MAGIC
 *   OskSscHeader.reserved[2] = total byte size of extension block (including OskSscExtHeader and its sections)
 * Existing v1 paks have reserved[0..3] == 0 and continue to work unchanged. */
#define OSK_SSC_EXT_MAGIC OSK_FOURCC('O', 'S', 'X', '1')
#define OSK_SSC_EXT_VERSION 1u

enum {
    OSK_SSC_EXT_REVERBS = 0,     /* OskSscReverb[], sorted by form_id */
    OSK_SSC_EXT_ACOUSTIC_SPACES, /* OskSscAcousticSpace[], sorted by form_id */
    OSK_SSC_EXT_CELL_ACOUSTICS,  /* OskSscCellAcoustic[], sorted by cell_form_id */
    OSK_SSC_EXT_WATER_SOUNDS,    /* OskSscWaterSound[], sorted by water_form_id */
    OSK_SSC_EXT_TRACK_LOOPS,     /* OskSscTrackLoop[], sorted by track_index */
    OSK_SSC_EXT_SNCT,            /* OskSscSoundCategory[], sorted by form_id */
    OSK_SSC_EXT_SOPM,            /* OskSscSoundOutput[], sorted by form_id */
    OSK_SSC_EXT_SNDR_LINKS,      /* OskSscSndrLink[], sorted by sndr_form_id */
    OSK_SSC_EXT_COUNT
};

typedef struct OskSscExtHeader {
    u32 magic;       /* OSK_SSC_EXT_MAGIC */
    u16 version;     /* OSK_SSC_EXT_VERSION */
    u16 header_size; /* sizeof(OskSscExtHeader) */
    OskSscSection sec[OSK_SSC_EXT_COUNT]; /* offsets are relative to payload start */
    u32 reserved[2];
} OskSscExtHeader;
OSK_STATIC_ASSERT(sizeof(OskSscExtHeader) == 8 + 8 * OSK_SSC_EXT_COUNT + 8, "OskSscExtHeader size");

/* REVB record (all 14 I3DL2 parameters from Skyrim.esm REVB DATA). */
typedef struct OskSscReverb {
    u32 form_id;
    u16 decay_ms;           /* 0..20000 ms (reverberation decay time) */
    u16 hf_ref_hz;          /* 20..20000 Hz (HF reference frequency) */
    s8 room_filter_db;      /* -100..0 dB (room master filter) */
    s8 room_hf_filter_db;   /* -100..0 dB (room HF filter) */
    s8 reflections_db;      /* -100..10 dB (early reflections gain) */
    s8 reverb_amp_db;       /* -100..20 dB (late reverb gain) */
    u8 decay_hf_ratio_pct;  /* 10..200 (percent, 100 = 1.00) */
    u8 reflect_delay_ms;    /* 0..255 ms (early reflection delay) */
    u8 reverb_delay_ms;     /* 0..100 ms (late reverb delay) */
    u8 diffusion_pct;       /* 0..100% */
    u8 density_pct;         /* 0..100% */
    u8 flags;               /* REVB DATA byte 13 */
    u8 pad[2];
    char name[28];          /* EDID, NUL-terminated */
} OskSscReverb;             /* 48 B */
OSK_STATIC_ASSERT(sizeof(OskSscReverb) == 48, "OskSscReverb size");

/* ASPC record (Acoustic Space). */
typedef struct OskSscAcousticSpace {
    u32 form_id;
    u32 ambient_sound;      /* SNAM: SNDR/SOUN ambient loop form_id (0 = none) */
    u32 region_override;    /* RDAT: REGN form_id for region sound override (0 = none) */
    u32 reverb_index;       /* BNAM -> index into OSK_SSC_EXT_REVERBS (OSK_SSC_NONE = none) */
} OskSscAcousticSpace;      /* 16 B */
OSK_STATIC_ASSERT(sizeof(OskSscAcousticSpace) == 16, "OskSscAcousticSpace size");

/* Per-cell acoustic space (XCAS) and water type (XCWT). */
typedef struct OskSscCellAcoustic {
    u32 cell_form_id;
    u32 acoustic_space_index; /* index into OSK_SSC_EXT_ACOUSTIC_SPACES (OSK_SSC_NONE = none) */
    u32 water_form_id;        /* XCWT WATR form_id (0 = default/none) */
    u32 flags;                /* bit 0 = interior */
} OskSscCellAcoustic;         /* 16 B */
OSK_STATIC_ASSERT(sizeof(OskSscCellAcoustic) == 16, "OskSscCellAcoustic size");

/* WATR SNAM water ambient loop. */
typedef struct OskSscWaterSound {
    u32 water_form_id;
    u32 ambient_sound;      /* SNAM: SNDR/SOUN form_id */
} OskSscWaterSound;         /* 8 B */
OSK_STATIC_ASSERT(sizeof(OskSscWaterSound) == 8, "OskSscWaterSound size");

/* MUST LNAM mid-track loop cue points. */
typedef struct OskSscTrackLoop {
    u32 track_index;        /* index into OSK_SSC_SEC_TRACKS */
    u32 loop_count;         /* 0 = infinite loop, >0 = repeat count */
    f32 loop_begin_sec;     /* LNAM @0 */
    f32 loop_end_sec;       /* LNAM @4 */
} OskSscTrackLoop;          /* 16 B */
OSK_STATIC_ASSERT(sizeof(OskSscTrackLoop) == 16, "OskSscTrackLoop size");

/* SNCT Sound Category parent-child hierarchy. */
enum {
    OSK_SSC_SNCTF_MUTE_SUBMERGED = 1u << 0,
    OSK_SSC_SNCTF_ON_MENU = 1u << 1,
    OSK_SSC_SNCTF_PAUSE_MENU = 1u << 2,
    OSK_SSC_SNCTF_PAUSE_LOAD = 1u << 3
};
typedef struct OskSscSoundCategory {
    u32 form_id;
    u32 parent_form_id;     /* PNAM (0 = root) */
    u32 flags;              /* FNAM */
    u16 static_vol_u16;     /* VNAM (0..65535 -> 0..1) */
    u16 default_menu_u16;   /* UNAM (0..65535 -> 0..1) */
    u8 category;            /* resolved OSK_SCAT_* */
    u8 pad[3];
    char name[28];          /* EDID */
} OskSscSoundCategory;      /* 48 B */
OSK_STATIC_ASSERT(sizeof(OskSscSoundCategory) == 48, "OskSscSoundCategory size");

/* SOPM Output Model extra parameters (NAM1 reverb send %, MNAM type, ONAM channel weights). */
typedef struct OskSscSoundOutput {
    u32 form_id;
    u32 mnam_type;          /* MNAM (0 = Mono, 1 = Stereo / uses ONAM) */
    u8 nam1_flags;          /* NAM1[0] */
    u8 reverb_send_pct;     /* NAM1[3] (0..100%) */
    u8 has_onam;            /* 1 if ONAM channel weights present */
    u8 pad;
    u8 onam_weights[24];    /* ONAM 24-byte channel matrix weights (0..100) */
} OskSscSoundOutput;        /* 36 B */
OSK_STATIC_ASSERT(sizeof(OskSscSoundOutput) == 36, "OskSscSoundOutput size");

/* SNDR -> SNCT / SOPM cross-reference for runtime reverb send % and hierarchical SNCT volume. */
typedef struct OskSscSndrLink {
    u32 sndr_form_id;
    u32 snct_index;         /* index into OSK_SSC_EXT_SNCT (OSK_SSC_NONE = none) */
    u32 sopm_index;         /* index into OSK_SSC_EXT_SOPM (OSK_SSC_NONE = none) */
    u32 pad;
} OskSscSndrLink;           /* 16 B */
OSK_STATIC_ASSERT(sizeof(OskSscSndrLink) == 16, "OskSscSndrLink size");

static inline const OskSscExtHeader *osk_ssc_ext_header(const void *payload, u32 payload_size) {
    const OskSscHeader *h = (const OskSscHeader *)payload;
    if (!h || h->reserved[1] != OSK_SSC_EXT_MAGIC || h->reserved[0] < sizeof(OskSscHeader) ||
        (h->reserved[0] & 7u) != 0 || (u64)h->reserved[0] + sizeof(OskSscExtHeader) > payload_size)
        return NULL;
    const OskSscExtHeader *eh = (const OskSscExtHeader *)((const u8 *)payload + h->reserved[0]);
    if (eh->magic != OSK_SSC_EXT_MAGIC || eh->version != OSK_SSC_EXT_VERSION || eh->header_size != sizeof(*eh))
        return NULL;
    return eh;
}

static inline const void *osk_ssc_ext_section(const void *payload, u32 payload_size, u32 ext_sec, u32 *count) {
    if (count) *count = 0;
    const OskSscExtHeader *eh = osk_ssc_ext_header(payload, payload_size);
    if (!eh || ext_sec >= OSK_SSC_EXT_COUNT || !eh->sec[ext_sec].count) return NULL;
    if (count) *count = eh->sec[ext_sec].count;
    return (const u8 *)payload + eh->sec[ext_sec].offset;
}

/* ------------------------------------------------------------------ Second extension block ("OSX2")
 *   OskSscHeader.reserved[3] = byte offset of OskSscExt2Header from payload start (8-byte aligned; 0 = none)
 * New sections may be added at the end: a reader treats those beyond sec_count as empty. */
#define OSK_SSC_EXT2_MAGIC OSK_FOURCC('O', 'S', 'X', '2')

enum {
    OSK_SSC_EXT2_MUSIC_CUES = 0, /* OskSscMusicCues[], sorted by track_index */
    OSK_SSC_EXT2_CUE_TIMES,      /* f32[], seconds, ascending per track */
    OSK_SSC_EXT2_WORLDS,         /* OskSscWorld[], sorted by form_id */
    OSK_SSC_EXT2_COUNT
};

typedef struct OskSscExt2Header {
    u32 magic;
    u32 sec_count; /* sections present, <= OSK_SSC_EXT2_COUNT known to the writer */
    OskSscSection sec[OSK_SSC_EXT2_COUNT]; /* offsets from payload start */
} OskSscExt2Header;

/* MUST FNAM + BNAM: where a track may be left (combat music), and the finale that ends it. */
typedef struct OskSscMusicCues {
    u64 finale_key; /* music.osk key, 0 = none */
    u32 track_index;
    u32 first_cue;  /* into OSK_SSC_EXT2_CUE_TIMES */
    u32 cue_count;
    u32 pad;
} OskSscMusicCues; /* 24 B */
OSK_STATIC_ASSERT(sizeof(OskSscMusicCues) == 24, "OskSscMusicCues size");

typedef struct OskSscWorld {
    u32 form_id;
    u32 music_type; /* WRLD ZNAM as an index, OSK_SSC_NONE */
} OskSscWorld;

static inline const void *osk_ssc_ext2_section(const void *payload, u32 payload_size, u32 sec, u32 elem, u32 *count) {
    const OskSscHeader *h = (const OskSscHeader *)payload;
    if (count) *count = 0;
    if (!h || payload_size < sizeof *h || h->reserved[3] < sizeof *h || (h->reserved[3] & 7u) ||
        (u64)h->reserved[3] + 8 > payload_size)
        return NULL;
    const OskSscExt2Header *e = (const OskSscExt2Header *)((const u8 *)payload + h->reserved[3]);
    if (e->magic != OSK_SSC_EXT2_MAGIC || sec >= e->sec_count || e->sec_count > 64u ||
        (u64)h->reserved[3] + 8 + 8u * (u64)e->sec_count > payload_size)
        return NULL;
    const OskSscSection s = e->sec[sec];
    if (!s.count || (s.offset & 3u) || (u64)s.offset + (u64)s.count * elem > payload_size) return NULL;
    if (count) *count = s.count;
    return (const u8 *)payload + s.offset;
}

/* Bit for an hour in [0, 24). */
static inline u64 osk_ssc_hour_bit(f32 hour) {
    int h = (int)(hour * 2.0f);
    if (h < 0) h = 0;
    if (h > 47) h = 47;
    return 1ull << h;
}

#endif
