/* engine/hud: read-only view of any OSKU art file (shared/include/osk/hud.h) for menus that bake their own movie
 * (T-CHARGEN: racemenu.osk from `osk-hud bake-racemenu`). Same text layout as the HUD (hud_art.c: Flash 2 px gutter,
 * baseline = top + ascent), but per-file instead of the process-wide HUD art, and quads carry
 * `image_base + image` so the app can keep this file's images next to hud.osk's. Platform-free, no allocation. */
#ifndef OSK_ENGINE_HUD_VIEW_H
#define OSK_ENGINE_HUD_VIEW_H

#include <osk/hud.h>

#include "hud/hud.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct OskHudView {
    const u8 *base;
    u32 size;
    u32 image_base;
    const OskHudFile *hdr;
    const OskHudImage *images;
    const OskHudSprite *sprites;
    const OskHudFont *fonts;
    const OskHudGlyph *glyphs;
} OskHudView;

/* Validates `file` (OSKU v1). Returns 0, -1 when invalid (the view is then empty). */
int osk_hud_view_init(OskHudView *v, const void *file, u32 size, u32 image_base);
const OskHudSprite *osk_hud_view_sprite(const OskHudView *v, const char *name);
/* Sprite at its layout position + (dx, dy), modulated by rgba (0xAABBGGRR). */
void osk_hud_view_sprite_at(const OskHudView *v, OskHudList *o, const OskHudSprite *s, f32 dx, f32 dy, u32 rgba);
/* T-SKILLS: columns [x0, x1) (sprite pixels, clipped to 0..w) of a sprite at its layout position + (dx, dy): meter fills. */
void osk_hud_view_sprite_span(const OskHudView *v, OskHudList *o, const OskHudSprite *s, f32 dx, f32 dy, f32 x0, f32 x1,
                              u32 rgba);
int osk_hud_view_has(const OskHudView *v, u32 code); /* a font of the art can draw this character */
f32 osk_hud_view_text_width(const OskHudView *v, f32 px, const char *s);
/* One line in a box (align 0 left, 1 right, 2 centre) in the file's font closest to px. */
void osk_hud_view_text(const OskHudView *v, OskHudList *o, f32 px, f32 x, f32 y, f32 w, int align, u32 rgba, const char *s);
void osk_hud_view_text_font(const OskHudView *v, OskHudList *o, const char *family,
                          f32 px, f32 x, f32 y, f32 w, int align, u32 rgba, const char *s);
/* Text in a baked anchor box ("text_*"): its font size, alignment and colour (rgba 0) times `alpha`; wraps words to
 * the box width when `wrap` (lines below each other at the font's line height). Returns the lines drawn. */
int osk_hud_view_anchor(const OskHudView *v, OskHudList *o, const char *anchor, u32 rgba, f32 alpha, int wrap,
                        const char *s);
/* Same anchor with an explicit OSKU font name (menus combine several movies/font families). */
int osk_hud_view_anchor_font(const OskHudView *v, OskHudList *o, const char *anchor, const char *font,
                              u32 rgba, f32 alpha, int wrap, const char *s);
void osk_hud_rect(OskHudList *o, f32 x, f32 y, f32 w, f32 h, u32 rgba);

#ifdef __cplusplus
}
#endif

#endif
