/* engine/ui/racemenu (T-CHARGEN): Skyrim's RaceSex menu (character creation) laid out from the baked racesex_menu
 * movie (racemenu.osk, `osk-hud bake-racemenu`) the way its ActionScript does it:
 *  - category bar at the top (Race, Body, Head, Face, Eyes, Brow, Mouth; L/R switch, centred list with the
 *    movie's per-slot alpha), LB / RB button hints;
 *  - Race: the narrow panel list of the playable races + the race description under the head;
 *  - other categories: the wide panel of sliders (label + track + thumb at the value);
 *  - bottom bar: [Square] Done, [Circle] Back, NAME <name>, RACE <race>;
 *  - Done -> "Finish and name your character?" (Yes / No) -> name entry (the app opens the system IME and returns the
 *    text with osk_racemenu_name_result; when no IME is available, an on-screen keyboard in the same font).
 * Every look change sets a dirty flag; the app rebuilds the head + body (osk_cg_build) when it takes it.
 * Platform-free; layout output is an OskHudList (rects drawn first, then quads; quad images = image_base + 0 art,
 * + 1 glyphs). Without the art file the menu still works and lays out rects + text-free placeholders. */
#ifndef OSK_ENGINE_UI_RACEMENU_H
#define OSK_ENGINE_UI_RACEMENU_H

#include <osk/types.h>

#include "chargen/chargen.h"
#include "hud/hud.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    OSK_RM_BTN_UP = 1u << 0, OSK_RM_BTN_DOWN = 1u << 1, OSK_RM_BTN_LEFT = 1u << 2, OSK_RM_BTN_RIGHT = 1u << 3,
    OSK_RM_BTN_CROSS = 1u << 4, OSK_RM_BTN_CIRCLE = 1u << 5, OSK_RM_BTN_SQUARE = 1u << 6, OSK_RM_BTN_TRIANGLE = 1u << 7,
    OSK_RM_BTN_LT = 1u << 8, OSK_RM_BTN_RT = 1u << 9, OSK_RM_BTN_START = 1u << 10
};

typedef struct OskRaceMenuInput {
    u32 pressed; /* OSK_RM_BTN_* this frame */
    u32 held;    /* OSK_RM_BTN_* held (auto-repeat on left / right / up / down) */
    f32 lx;      /* left stick x -1..1 (slider drag) */
    /* Optional trailing fields (zero-init safe): right stick for RaceSexCamera orbit & zoom */
    f32 rx, ry;
} OskRaceMenuInput;

/* Dedicated Facial Hair / Beard category appended after OSK_CG_CAT_COUNT. */
#define OSK_RM_CAT_FACIAL_HAIR OSK_CG_CAT_COUNT
#define OSK_RM_CAT_COUNT (OSK_CG_CAT_COUNT + 1u)

/* RaceSexCamera zoom/orbit state (Skyrim LE RaceSexCamera parity). */
typedef struct OskRaceCamera {
    f32 yaw;       /* orbit yaw offset in radians (0 = facing character front) */
    f32 pitch;     /* orbit pitch offset in radians */
    f32 zoom;      /* 0.0 = full body .. 1.0 = face close-up */
    f32 distance;  /* computed camera distance in Skyrim units (58..168) */
    f32 target_z;  /* focus height above player feet (72..116) */
} OskRaceCamera;

enum { OSK_RM_CLOSED = 0, OSK_RM_EDIT, OSK_RM_CONFIRM, OSK_RM_NAME, OSK_RM_DONE };

typedef struct OskRaceMenu OskRaceMenu;

OskRaceMenu *osk_racemenu_create(void);
void osk_racemenu_destroy(OskRaceMenu *m);
/* racemenu.osk (kept by the caller). image_base: added to the file's image indices in the output quads. 0 / -1. */
int osk_racemenu_set_art(OskRaceMenu *m, const void *file, u32 size, u32 image_base);
/* The look the menu opens with: `look`, or the default when there is none. */
void osk_racemenu_first_look(const OskCgLook *look, OskCgLook *out);
/* Opens with `look` (race 0 = the default: Nord male, the game's first preset). new_game: Back cannot leave. */
void osk_racemenu_open(OskRaceMenu *m, const OskCgLook *look, int new_game);
void osk_racemenu_close(OskRaceMenu *m);
void osk_racemenu_update(OskRaceMenu *m, const OskRaceMenuInput *in, f32 dt);
void osk_racemenu_build(OskRaceMenu *m, OskHudList *out);

u32 osk_racemenu_state(const OskRaceMenu *m);    /* OSK_RM_* */
u32 osk_racemenu_category(const OskRaceMenu *m); /* OSK_CG_CAT_* */
const OskCgLook *osk_racemenu_look(const OskRaceMenu *m);
int osk_racemenu_take_dirty(OskRaceMenu *m);     /* 1 once after each look change */
/* 1 once when the name entry opens: the app shows the system IME (then calls name_result). 0 = keep the on-screen
 * keyboard (call osk_racemenu_use_osk). */
int osk_racemenu_take_ime_request(OskRaceMenu *m);
void osk_racemenu_use_osk(OskRaceMenu *m);
/* IME result: the name (Latin-1, trimmed; empty keeps the previous) -> DONE; NULL = cancelled -> back to editing. */
int osk_racemenu_name_result(OskRaceMenu *m, const char *name);

/* Query current RaceSexCamera zoom/orbit state (driven by right stick, Triangle toggle, and active category). */
void osk_racemenu_camera(const OskRaceMenu *m, OskRaceCamera *out);

/* Native Vita SceImeDialog text-input abstraction (weak-linked under __vita__, automatic D-pad grid fallback). */
int osk_ime_available(void);
int osk_ime_open(const char *title, const char *initial, u32 max_len);
/* Returns 0 while running, 1 on confirmed (written to out_buf), -1 on cancelled / unavailable. */
int osk_ime_poll(char *out_buf, u32 cap);
void osk_ime_close(void);

/* Stats of the last build (HOST / EMULATOR measurements). */
typedef struct OskRaceMenuStats { u32 quads, rects, build_us; } OskRaceMenuStats;
const OskRaceMenuStats *osk_racemenu_stats(const OskRaceMenu *m);

#ifdef __cplusplus
}
#endif

#endif
