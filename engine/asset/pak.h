/* OSKP archive mounting and key lookup (engine/asset, owner D).
 *
 * Mount reads the header + TOC once (synchronous; call at load time, never in the frame loop).
 * Lookups are binary searches on the sorted TOC. Several paks can be mounted; osk_assets_find()
 * searches .osmod packages before base archives. Each group is searched in reverse
 * mount order. Physical enumeration stays in the order of the mount calls.
 * Main thread only for mount/unmount; osk_pak_find/osk_assets_find are read-only and may be called
 * from any thread while no mount/unmount is in progress.
 */
#ifndef OSK_ASSET_PAK_H
#define OSK_ASSET_PAK_H

#include <osk/pak.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OSK_PAK_MAX_MOUNTS 160 /* 64 -> 160: the menus, book and lock paks (2026-12-11). 32 -> 64: the full-game data set has 45 paks; at 32 scripts.osk and the player paks were refused (HARDWARE 31e2d6d: "quests disabled"). Earlier: G1: 16 were all used on main (app 7, audio 4, actor 6, ...); player paks need more. T-INTROVIS: 24 -> 32, the full data set mounts 23-24 before the optional overlays (meshes_fix, actors_npc_fix, actors_npc_fix_tex) */

typedef struct OskPak OskPak;

/* Returns NULL on failure (logged). A path that is mounted already: the same pak, which then takes one more unmount
 * (entry pointers stay good). */
OskPak *osk_pak_mount(const char *path);
/* Caller must ensure no stream request referencing this pak is outstanding. */
void osk_pak_unmount(OskPak *pak);
void osk_pak_unmount_all(void);

const OskPakEntry *osk_pak_find(const OskPak *pak, u64 key);
/* Global lookup across all mounted paks, newest first. *out_pak (optional) receives the owner. */
const OskPakEntry *osk_assets_find(u64 key, OskPak **out_pak);

u32 osk_pak_entry_count(const OskPak *pak);
const OskPakEntry *osk_pak_entries(const OskPak *pak);
u32 osk_pak_build_id(const OskPak *pak);
const char *osk_pak_path(const OskPak *pak);
u32 osk_pak_mount_count(void);
/* i-th mounted pak in mount order (NULL past the end): diagnostics (T-WORLD TOC memory) */
OskPak *osk_pak_mounted(u32 i);

/* Synchronous payload read (load-time only, e.g. world index). Returns bytes or negative OskResult.
 * Reads [offset, offset+size) of the entry's stored payload. */
s64 osk_pak_read_sync(const OskPak *pak, const OskPakEntry *e, u32 offset, void *dst, u32 size);
/* A whole entry in memory of its own (free()); NULL = no memory, or it cannot be read. */
void *osk_pak_read_new(OskPak *pak, const OskPakEntry *e);

/* ---- reading ahead, for the start of the program (pak_ahead.c) ----
 * A thread opens the paks that are going to be mounted and reads what will be asked for, while the caller does work that
 * needs no files. It is only quicker: osk_pak_mount takes a pak that is open already, osk_pak_read_new an entry and
 * osk_pak_read_sync a part of a pak that is in memory, and all three do the work themselves where the thread has not
 * begun with it. The order of the mounts stays the caller's. A name that is not there, or is never mounted, does no harm. */
typedef struct OskPakAhead {
    const char *name; /* behind `root`, with a static life */
    u64 key;          /* the entry; or one of: */
} OskPakAhead;
#define OSK_PAK_AHEAD_OPEN 0ull /* the pak: its header and its table of contents. Before anything else of the same name */
#define OSK_PAK_AHEAD_ALL 1ull  /* all of the pak in memory until osk_pak_ahead_end: many small reads */
#define OSK_PAK_AHEAD_MAX 160
void osk_pak_ahead_start(const char *root, const OskPakAhead *list, u32 n);
/* The thread stops, and what nobody took goes. Before the first unmount. */
void osk_pak_ahead_end(void);

#ifdef __cplusplus
}
#endif
#endif
