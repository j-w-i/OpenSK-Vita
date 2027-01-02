/* engine/ui/name_keys: the on-screen keyboard a name is typed with (the character's in the race menu, an item's at the
 * enchanting table). Platform-free: fed with OSK_RM_BTN_* presses, laid out into an OskHudList in the font of `v`. */
#ifndef OSK_UI_NAME_KEYS_H
#define OSK_UI_NAME_KEYS_H

#include "hud/hud_view.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct OskRepeat { u32 btn; f32 t; } OskRepeat;
/* Pressed, or held with auto-repeat (0.35 s, then every 0.07 s). */
int osk_repeat_fire(OskRepeat *r, u32 pressed, u32 held, u32 btn, f32 dt);

typedef struct OskNameKeys {
    int on;          /* the keys show; off = the box alone */
    int cyr, cyr_on; /* the font has Cyrillic letters; the keyboard shows them */
    u32 r, c;        /* the key it is on */
    OskRepeat rep;
} OskNameKeys;
enum { OSK_KEYS_BUSY = 0, OSK_KEYS_OK = 1, OSK_KEYS_BACK = -1 };
void osk_name_keys_open(OskNameKeys *k, const OskHudView *v);
/* Types into `name` (UTF-8, at most max_bytes and the 0). Returns OSK_KEYS_*. */
int osk_name_keys_type(OskNameKeys *k, char *name, u32 max_bytes, u32 pressed, u32 held, f32 dt);
void osk_name_keys_layout(const OskNameKeys *k, const OskHudView *v, OskHudList *o, const char *title, const char *name);

#ifdef __cplusplus
}
#endif

#endif
