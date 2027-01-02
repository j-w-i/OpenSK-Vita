/* Baked original menus (OSKU v1). No allocations, IO, rasterization or GPU work here. */
#ifndef OSK_MENU_ART_H
#define OSK_MENU_ART_H
#include "hud/hud_view.h"
#include "ui/ui.h"

#ifdef __cplusplus
extern "C" {
#endif

/* map.osk (osk/map.h): copies the places and child worlds. Returns 0, or -1 (invalid). NULL clears. */
int osk_ui_set_map(const void *file, u32 size);
int osk_ui_map_load(const char *root); /* ... from the data folder */
/* Caller owns the bytes until clear/replacement. Invalid files clear the view. */
int osk_ui_set_art(const void *file, u32 size);
/* Builds a supported screen, returning 1. Returns 0 for the existing rect fallback. */
int osk_ui_build_art(OskHudList *out, const OskUiContext *ctx);
int osk_ui_over_build(OskHudList *out); /* over the movie of a menu: the keyboard for an item's name. 1 = something */
const OskHudView *ui_menu_art(void);
void ui_menu_sprite(OskHudList *o, const char *name);
void ui_menu_anchor(OskHudList *o, const char *name, f32 alpha, const char *text);
void ui_menu_system(OskHudList *o, const char *date);
void ui_menu_system_categories(OskHudList *o, const char *const *labels, int count, int selected);
void ui_menu_title(OskHudList *o, const char *const *labels, int count, int selected, const int *enabled);
#ifdef __cplusplus
}
#endif
#endif
