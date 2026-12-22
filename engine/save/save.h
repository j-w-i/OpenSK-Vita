/* Save games (engine/save). Owner: U1.
 *
 * File format "OSKV" v1 (little endian, docs/save/SAVE_FORMAT.md):
 *   OskSaveHeader (128 B, own CRC32)                     summary for slot lists: build, playtime, location, label
 *   chunk*: OskSaveChunk (16 B: fourcc, version, size, CRC32 of the first 12 header bytes + payload) + payload
 *           zero-padded to 4 B
 * The reader validates the header CRC, the file size and every chunk CRC before anything is applied, so a torn
 * or bit-flipped file is rejected as a whole. Unknown chunks are skipped (forward compatible); a chunk with a newer
 * version than the reader knows is the consumer's call (osk_save_find returns the version).
 *
 * Producers (app layer, UI) append chunks with an OskSaveWriter over a caller buffer, then finish with the
 * header metadata. Serialisation happens on the game thread (bounded, measured); file IO happens on the save
 * worker thread (save_io.c): temp file, read back, rename, with a .bak on platforms whose rename cannot replace.
 *
 * Slots: OSK_SAVE_SLOT_QUICK (quicksave.oss) and 1..3 (slotN.oss) under the save directory
 * (Vita ux0:data/opensk/saves/, host <data root>saves/ or any directory given to osk_save_io_init). */
#ifndef OSK_SAVE_H
#define OSK_SAVE_H

#include <osk/types.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OSK_SAVE_MAGIC OSK_FOURCC('O', 'S', 'K', 'V')
#define OSK_SAVE_VERSION 1u
/* What the chunks hold, in bits 24..31 of the header's flags (0: saves before it). Raise it when a chunk changes so that an
 * older build would read it wrongly or start that part afresh: such a build then refuses the save instead of spoiling it. */
#define OSK_SAVE_REVISION 1u
#define OSK_SAVE_ALIGN 4u

typedef struct OskSaveHeader {
    u32 magic;          /* OSK_SAVE_MAGIC */
    u16 version;        /* OSK_SAVE_VERSION */
    u16 header_size;    /* sizeof(OskSaveHeader) */
    u32 file_size;      /* header + chunks */
    u32 chunk_count;
    u32 build_hash;     /* engine build (git hash prefix); informational, not a compatibility gate */
    u32 flags;          /* OSK_SAVEF_* */
    u64 timestamp;      /* wall clock, seconds since 1970 (0 = unknown) */
    u64 playtime_ms;    /* accumulated unpaused play time */
    u32 world_form;     /* current/last exterior world */
    u32 interior_cell;  /* 0 = exterior */
    f32 pos[3];         /* player feet */
    f32 game_hour;
    u32 game_day;
    char label[48];     /* human readable location, NUL terminated; the character's name from byte 32 on */
    u32 save_index;     /* monotonically increasing per session/profile (newest wins for "Continue") */
    u32 reserved;       /* the character's level (0 in older saves: see osk_save_level) */
    u32 header_crc;     /* CRC32 of the header with this field = 0 */
} OskSaveHeader;
OSK_STATIC_ASSERT(sizeof(OskSaveHeader) == 128, "OskSaveHeader size");

/* bits 8..15 level (capped at 255; the full level is in `reserved`), 16..23 race (form - 13740h + 1), 24..31 revision.
 * PACKED_LABEL: label holds "place\0name\0" back to back (a name longer than 15 characters). */
enum {
    OSK_SAVEF_QUICK = 1u << 0,
    OSK_SAVEF_NEW_GAME = 1u << 1,
    OSK_SAVEF_PACKED_LABEL = 1u << 2,
    OSK_SAVEF_AUTO = 1u << 3
};

typedef struct OskSaveChunk {
    u32 fourcc;
    u32 version;
    u32 size;           /* payload bytes (without padding) */
    u32 crc;            /* CRC32 over fourcc, version, size, then the payload */
} OskSaveChunk;

/* Chunk ids used by the engine. */
#define OSK_SAVE_CHUNK_PLAYER OSK_FOURCC('P', 'L', 'Y', 'R')   /* app: position, heading, camera */
#define OSK_SAVE_CHUNK_LOCATION OSK_FOURCC('L', 'O', 'C', 'N') /* app: world / interior */
#define OSK_SAVE_CHUNK_ENV OSK_FOURCC('E', 'N', 'V', 'T')      /* app: clock, weather selection */
#define OSK_SAVE_CHUNK_QUEST OSK_FOURCC('Q', 'U', 'S', 'T')    /* osk_quest_save blob (quests, globals, refs, VM) */
#define OSK_SAVE_CHUNK_MAP OSK_FOURCC('M', 'A', 'P', 'D')      /* ui: discovered map markers */
#define OSK_SAVE_CHUNK_FOG OSK_FOURCC('F', 'O', 'G', 'W')      /* ui: where the player has been (the local map's fog of war) */
#define OSK_SAVE_CHUNK_THUMB OSK_FOURCC('T', 'H', 'M', 'B')    /* optional downsampled thumbnail (OskSaveThumbHeader + pixels) */
#define OSK_SAVE_CHUNK_ACTORS OSK_FOURCC('A', 'C', 'T', 'R')   /* A1: osk_actors_save blob (dead refs, moved actors) */
#define OSK_SAVE_CHUNK_COMBAT OSK_FOURCC('C', 'M', 'B', 'T')   /* A1: app: player combat state + NPC combatant registry */
#define OSK_SAVE_CHUNK_MADE OSK_FOURCC('M', 'A', 'D', 'E')
#define OSK_SAVE_CHUNK_BOOKS OSK_FOURCC('B', 'O', 'O', 'K') /* app: skill books read */
#define OSK_SAVE_CHUNK_INVENTORY OSK_FOURCC('I', 'N', 'V', 'T') /* I1: osk_inv_save (player inventory + effects) */
#define OSK_SAVE_CHUNK_WORLD_ITEMS OSK_FOURCC('W', 'I', 'T', 'M') /* I1: osk_witems_save (taken refs, dropped items) */
#define OSK_SAVE_CHUNK_LOOT OSK_FOURCC('L', 'O', 'O', 'T')     /* I1: osk_loot_save (containers/corpses the player changed) */
#define OSK_SAVE_CHUNK_FAVORITES OSK_FOURCC('F', 'A', 'V', 'S') /* osk_favorites_save */
#define OSK_SAVE_CHUNK_MAGIC OSK_FOURCC('M', 'A', 'G', 'C')    /* M1: OskMagicSave (known/equipped spells, shout cooldown, Light) */
#define OSK_SAVE_CHUNK_PHYS OSK_FOURCC('P', 'H', 'Y', 'S')     /* optional moved physics clutter bodies */
#define OSK_SAVE_CHUNK_WSTA OSK_FOURCC('W', 'S', 'T', 'A')     /* optional world/door/weather/IMAD/active-anim deltas */
#define OSK_SAVE_CHUNK_XDAT OSK_FOURCC('X', 'D', 'A', 'T')     /* optional extended per-instance ExtraData */

u32 osk_crc32(u32 crc, const void *data, size_t size); /* crc = 0 to start; standard reflected 0xEDB88320 */
u32 osk_save_build_hash(void);

/* ---- writer ---- */
typedef struct OskSaveWriter {
    u8 *buf;
    u32 cap, used;
    u32 chunks;
    u32 open_at;        /* offset of the open chunk header, 0 = none */
    int overflow;
} OskSaveWriter;

typedef struct OskSaveMeta {
    u64 playtime_ms;
    u32 world_form, interior_cell;
    f32 pos[3];
    f32 game_hour;
    u32 game_day;
    u32 flags;
    u32 save_index;
    const char *label;  /* place, 31 characters */
    const char *name;   /* the character (15 characters; up to 31 packed after a short place name) */
    u32 level, race;    /* race: RACE form of a playable race */
} OskSaveMeta;

/* What a save list shows about the character (older saves: "" and 0). */
const char *osk_save_name(const OskSaveHeader *h);
u32 osk_save_level(const OskSaveHeader *h);
u32 osk_save_race(const OskSaveHeader *h);

void osk_save_writer_init(OskSaveWriter *w, void *buf, u32 cap);
/* Appends a complete chunk. */
void osk_save_put(OskSaveWriter *w, u32 fourcc, u32 version, const void *data, u32 size);
/* In-place chunk: returns where the payload goes (NULL on overflow) and how much room is left; close it with
 * osk_save_end(w, bytes_written). Only one open chunk at a time. */
u8 *osk_save_begin(OskSaveWriter *w, u32 fourcc, u32 version, u32 *room);
void osk_save_end(OskSaveWriter *w, u32 size);
/* Writes the header. Returns the image size, 0 on overflow (buffer too small). */
u32 osk_save_finish(OskSaveWriter *w, const OskSaveMeta *meta);

/* ---- reader ---- */
typedef struct OskSaveImage {
    const u8 *base;
    u32 size;
    const OskSaveHeader *hdr;
} OskSaveImage;

/* Validates header, sizes and every chunk CRC. OSK_ERR_FORMAT on any mismatch. */
OskResult osk_save_parse(const void *data, u32 size, OskSaveImage *out);
/* Header only (slot lists read just the first 128 bytes). */
OskResult osk_save_check_header(const void *data, u32 size);
const void *osk_save_find(const OskSaveImage *img, u32 fourcc, u32 *size, u32 *version);

/* ---- files (synchronous; called by the worker, by tools and host tests) ---- */
/* Atomic replace: writes `path`.tmp, reads it back, then renames over `path` (see save_fs_*.c for the per-platform rename).
 * OSK_ERR_NOMEM: no room on the storage. Whatever fails, the save that was there stays. */
OskResult osk_save_write_file(const char *path, const void *data, u32 size);
/* Reads and validates a whole save (falls back to `path`.tmp, then `path`.bak, when the main file is missing or corrupt:
 * what a save cut off by a power loss leaves). Returns the size, or a negative OskResult; OSK_ERR_FORMAT = corrupt. */
s64 osk_save_read_file(const char *path, void *buf, u32 cap);
u64 osk_save_file_size(const char *path); /* a buffer this big can read it, whichever of the three it is (0: none) */
OskResult osk_save_read_header(const char *path, OskSaveHeader *out);
OskResult osk_save_remove_file(const char *path);
/* Platform layer (save_fs_vita.c / save_fs_host.c). */
OskResult osk_savefs_mkdir(const char *path);              /* OK if it exists */
OskResult osk_savefs_replace(const char *tmp, const char *dst); /* rename tmp -> dst, replacing dst */
OskResult osk_savefs_remove(const char *path);             /* OK if missing */
OskResult osk_savefs_write(const char *path, const void *data, u32 size); /* create/truncate + write + sync + close; NOMEM: storage full */
/* osk_savefs_replace where a rename cannot replace a file (the Vita), over its primitives (the host test runs it too). */
typedef struct OskSaveFsOps {
    int (*exists)(const char *path);
    OskResult (*rename_file)(const char *from, const char *to); /* `to` does not exist */
    OskResult (*remove)(const char *path);
} OskSaveFsOps;
OskResult osk_save_replace_steps(const OskSaveFsOps *fs, const char *tmp, const char *dst);
u64 osk_savefs_now(void);                                  /* seconds since 1970, 0 unknown */

/* ---- optional chunks: thumbnails (THMB), physics (PHYS), world state (WSTA), ExtraData (XDAT) ---- */
#define OSK_SAVE_THUMB_W 128u
#define OSK_SAVE_THUMB_H 72u
#define OSK_SAVE_THUMB_FMT_RGB565 1u /* 128x72x2 = 18432 B (18 KB) */
#define OSK_SAVE_THUMB_FMT_RGB888 2u /* 128x72x3 = 27648 B */
#define OSK_SAVE_THUMB_MAX_BYTES (OSK_SAVE_THUMB_W * OSK_SAVE_THUMB_H * 3u)

typedef struct OskSaveThumbHeader {
    u16 width;
    u16 height;
    u16 format; /* OSK_SAVE_THUMB_FMT_* */
    u16 flags;
} OskSaveThumbHeader;
OSK_STATIC_ASSERT(sizeof(OskSaveThumbHeader) == 8, "OskSaveThumbHeader size");

u32 osk_save_thumb_byte_size(u16 width, u16 height, u16 format);
u32 osk_save_thumb_downsample_rgba(const u8 *src_rgba, u32 src_w, u32 src_h, u32 src_stride,
                                   u16 dst_w, u16 dst_h, u16 format, void *dst_pixels);
int osk_save_thumb_to_rgba(const OskSaveThumbHeader *hdr, const void *pixels, u8 *dst_rgba, u32 dst_cap);
void osk_save_put_thumb(OskSaveWriter *w, u16 width, u16 height, u16 format, const void *pixels);
int osk_save_read_thumb(const OskSaveImage *img, OskSaveThumbHeader *out_hdr,
                        const void **out_pixels, u32 *out_bytes);
OskResult osk_save_read_file_thumb(const char *path, OskSaveThumbHeader *out_hdr,
                                   void *dst_pixels, u32 dst_cap, u32 *out_bytes);

typedef struct OskSavePhysBody {
    u32 ref_form;
    u32 cell_form;
    f32 pos[3];
    f32 rot[4];     /* quaternion xyzw */
    f32 lin_vel[3];
    f32 ang_vel[3];
    u32 flags;      /* bit 0: sleeping, bit 1: settled, bit 2: disabled */
} OskSavePhysBody;

typedef struct OskSaveDoorState {
    u32 ref_form;
    u8 open_state;  /* 0 closed, 1 opening, 2 open, 3 closing */
    u8 lock_level;  /* 0..100 */
    u8 locked;
    u8 flags;
    f32 open_frac;  /* 0..1 */
} OskSaveDoorState;

typedef struct OskSaveAnimState {
    u32 ref_form;
    u32 anim_hash;
    f32 anim_time;
    u32 flags;
} OskSaveAnimState;

typedef struct OskSaveWorldState {
    u32 weather_form;
    u32 prev_weather_form;
    f32 weather_blend;
    f32 weather_timer;
    u32 imad_form;
    f32 imad_strength;
    f32 imad_time;
    f32 timescale;
    u32 door_count;
    u32 anim_count;
} OskSaveWorldState;

typedef struct OskSaveExtraData {
    u32 ref_form;
    u32 owner_form;
    u32 ench_form;
    f32 charge;
    f32 health_pct;     /* tempering quality: 1.0 = base, >1.0 = tempered */
    u32 soul_level;
    u32 poison_form;
    u16 poison_count;
    u16 flags;
    char custom_name[32];
} OskSaveExtraData;

void osk_save_put_phys(OskSaveWriter *w, const OskSavePhysBody *bodies, u32 count);
u32 osk_save_read_phys(const OskSaveImage *img, OskSavePhysBody *out, u32 cap);

void osk_save_put_wsta(OskSaveWriter *w, const OskSaveWorldState *ws,
                       const OskSaveDoorState *doors, u32 door_count,
                       const OskSaveAnimState *anims, u32 anim_count);
int osk_save_read_wsta(const OskSaveImage *img, OskSaveWorldState *out_ws,
                       OskSaveDoorState *out_doors, u32 door_cap, u32 *out_door_count,
                       OskSaveAnimState *out_anims, u32 anim_cap, u32 *out_anim_count);

void osk_save_put_xdat(OskSaveWriter *w, const OskSaveExtraData *items, u32 count);
u32 osk_save_read_xdat(const OskSaveImage *img, OskSaveExtraData *out, u32 cap);

/* ---- slots + worker thread (save_io.c) ---- */
#define OSK_SAVE_SLOT_QUICK 0
#define OSK_SAVE_SLOTS 24          /* legacy count (quick + 23); preserved for backwards compatibility */
#define OSK_SAVE_MANUAL_FIRST 1
#define OSK_SAVE_MANUAL_SLOTS 64   /* slot1.oss .. slot64.oss */
#define OSK_SAVE_SLOT_AUTO_BASE (OSK_SAVE_MANUAL_FIRST + OSK_SAVE_MANUAL_SLOTS) /* 65: autosave1..3.oss */
#define OSK_SAVE_AUTO_SLOTS 3
#define OSK_SAVE_TOTAL_SLOTS (1 + OSK_SAVE_MANUAL_SLOTS + OSK_SAVE_AUTO_SLOTS) /* 68 */
#define OSK_SAVE_SLOT_SETTINGS OSK_SAVE_TOTAL_SLOTS /* settings.oss: WRITE/READ only, not listed by SCAN */

static inline int osk_save_slot_is_auto(int slot) {
    return slot >= OSK_SAVE_SLOT_AUTO_BASE && slot < OSK_SAVE_SLOT_AUTO_BASE + OSK_SAVE_AUTO_SLOTS;
}
static inline int osk_save_slot_is_manual(int slot) {
    return slot >= OSK_SAVE_MANUAL_FIRST && slot < OSK_SAVE_MANUAL_FIRST + OSK_SAVE_MANUAL_SLOTS;
}

typedef struct OskSaveSlotInfo {
    int valid;          /* 1 = header readable and consistent */
    int corrupt;        /* file exists but failed validation */
    OskSaveHeader hdr;
} OskSaveSlotInfo;

enum { OSK_SAVE_OP_NONE = 0, OSK_SAVE_OP_WRITE, OSK_SAVE_OP_READ, OSK_SAVE_OP_SCAN, OSK_SAVE_OP_DELETE };

typedef struct OskSaveIoResult {
    int op;             /* OSK_SAVE_OP_* that completed */
    int slot;
    OskResult result;
    const void *data;   /* READ: validated image (owned by the io module, valid until the next request) */
    u32 size;
    u32 io_us;          /* worker wall time for the job (platform clock) */
} OskSaveIoResult;

/* dir must end with '/'; created if missing. Starts the worker thread. read_cap = largest loadable save. */
OskResult osk_save_io_init(const char *dir, u32 read_cap);
void osk_save_io_shutdown(void);
const char *osk_save_io_dir(void);
void osk_save_slot_path(int slot, char *out, size_t cap);
int osk_save_io_busy(void);
/* Queue a job (one at a time; OSK_ERR_BUSY while the worker is busy). WRITE copies the image into the module's
 * buffer, so the caller may reuse `image` immediately. */
OskResult osk_save_io_write(int slot, const void *image, u32 size);
OskResult osk_save_io_read(int slot);
OskResult osk_save_io_scan(void);
OskResult osk_save_io_delete(int slot);
/* Main thread: returns 1 once per completed job. */
int osk_save_io_poll(OskSaveIoResult *out);
/* Last scan results (valid after a SCAN or WRITE completed). */
const OskSaveSlotInfo *osk_save_io_slot(int slot);
/* Newest valid slot by save_index then timestamp, -1 if none. */
int osk_save_io_latest(void);
/* The newest valid slot older than `slot` (-1: the newest of all), -1 if none. */
int osk_save_io_latest_before(int slot);

/* ---- the player died: back to the last save. Tick once a frame with wanted = the death camera is over. It reads the newest
 * save; when that one could not be read or applied (osk_save_reload_failed) the next older one, and so on; NONE_LEFT comes
 * once, when there is nothing (more) to load: the caller shows the title screen. wanted = 0 (alive again) starts over. */
typedef struct OskSaveReload { int tried /* slot + 1 */, reading, gave_up; } OskSaveReload;
typedef enum OskReloadStep { OSK_RELOAD_NOTHING = 0, OSK_RELOAD_READING /* *slot: its READ result is on the way */,
                             OSK_RELOAD_NONE_LEFT } OskReloadStep;
OskReloadStep osk_save_reload_tick(OskSaveReload *r, int wanted, int *slot);
void osk_save_reload_failed(OskSaveReload *r);
/* Highest save_index across all valid slots (0 if none). */
u32 osk_save_io_max_index(void);

/* ---- rotating autosaves (3 slots: autosave1..3.oss) ---- */
typedef enum OskAutosaveReason {
    OSK_AUTOSAVE_NONE = 0,
    OSK_AUTOSAVE_CELL,          /* cell / interior door transition */
    OSK_AUTOSAVE_TRAVEL,        /* fast travel */
    OSK_AUTOSAVE_WAIT,          /* about to wait */
    OSK_AUTOSAVE_REST,          /* about to sleep */
    OSK_AUTOSAVE_MENU_TIMER,    /* fAutosaveEveryXMins elapsed on character/tween menu */
    OSK_AUTOSAVE_SCRIPT,        /* Papyrus Game.RequestAutoSave() */
    OSK_AUTOSAVE_REQUEST_SAVE   /* Papyrus Game.RequestSave() */
} OskAutosaveReason;

typedef struct OskAutosaveConfig {
    int enabled;                /* master toggle (default 1) */
    int on_rest;                /* OskUiSettings.autosave_rest (default 1) */
    int on_wait;                /* OskUiSettings.autosave_wait (default 1) */
    int on_travel;              /* OskUiSettings.autosave_travel (default 1; covers fast travel & cell transitions) */
    int on_menu;                /* OskUiSettings.autosave_character (default 1): the settings' "Save on Pause" */
    f32 every_x_mins;           /* Skyrim.ini fAutosaveEveryXMins (default 15.0f; <= 0 disables menu timer) */
    f32 pause_health_limit;     /* Skyrim.ini fPlayerHealthSaveOnPauseLimit (default 0.25): no menu save at or below it */
} OskAutosaveConfig;

/* TESV.exe's rules (bSaveOnTravel / Wait / Rest / Pause):
 *  - a load door (OSK_AUTOSAVE_CELL): on arrival, no timer, as long as on_travel;
 *  - fast travel (OSK_AUTOSAVE_TRAVEL): before leaving, as long as on_travel. (Game.FastTravel runs inside a script,
 *    where nothing can be saved: on arrival);
 *  - a wait / a sleep: before the first hour goes by, on_wait / on_rest;
 *  - opening the character menus (MenuOpenHandler, bSaveOnPause): only when every_x_mins have passed since the last
 *    save of any kind (osk_save_autosave_note_saved), the player is not in combat and has more than
 *    pause_health_limit of their health (osk_save_autosave_set_player). */

void osk_save_autosave_configure(const OskAutosaveConfig *cfg);
void osk_save_autosave_get_config(OskAutosaveConfig *out);
void osk_save_autosave_reset(void);
void osk_save_autosave_drop(void); /* what was asked for belongs to a game that is over (another was loaded); the clock goes on */
void osk_save_autosave_tick(f32 dt_sec, int in_character_menu);
void osk_save_autosave_note_saved(void);                        /* any save written (manual, quick or auto): the menu timer restarts */
void osk_save_autosave_set_player(int in_combat, f32 health_frac); /* for the menu save's gate */
int osk_save_request_autosave(OskAutosaveReason reason);
int osk_save_next_auto_slot(void);
int osk_save_autosave_waiting(void); /* an autosave was asked for and not taken yet */
int osk_save_take_autosave_request(int *out_slot, OskAutosaveReason *out_reason);

#ifdef __cplusplus
}
#endif

#endif
