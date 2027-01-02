/* engine/hud: baked Skyrim HUD (T-HUD, audited against hudmenu.gfx in T-HUD2). Lays out the sprites and fonts
 * `osk-hud bake` extracted from the user's own interface/exported/hudmenu.gfx (shared/include/osk/hud.h) the way the
 * original HUD movie (HUDMenu.as and the clips' timelines, 24 fps) does:
 * - compass: frame + direction strip scrolled by the heading inside the movie's mask window; quest / enemy / location
 *   / player-set markers on the strip (UpdateCompassMarkers), clipped to the mask;
 * - health (shrinks to the centre), magicka (empties to the left), stamina (empties to the right), enchantment charge
 *   left / right: the "empty" art with the matching span of the "full" art on top. Each meter clip fades in over 39
 *   frames when fed (RunMeterAnim = PlayForward), holds to frame 199, then PlayReverse fades it out; stamina refilled =
 *   FadeOutStamina (39-frame fade). Values ease by +2 / -3 percent per frame (Components.Meter.Update);
 * - low magicka / stamina flashes (StartBlinking), shout meter glints + shout warning (FlashShoutMeter);
 * - enemy bar (eased) + brackets sized to the name + name; crosshair (target variant when a prompt shows);
 * - activation: verb + name lines centred under the crosshair, the button art left of the first line, item WEIGHT /
 *   VALUE line on the grey bar (SetCrosshairTarget);
 * - quest updates and skill increases (QuestNotification: animated letters, objectives, level meter);
 * - top-left messages (Messages.as), location banner (170-frame clip), sneak eye + label, arrow count, subtitles.
 * Text uses the baked Futura Condensed glyph atlases (fontconfig.txt symbols) with the fields' letterSpacing and
 * kerning. Platform-free, no allocation. */
#include <osk/hud.h>
#include <osk/utf8.h>

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "hud/hud.h"
#include "hud/hud_internal.h"

#define PI_F 3.14159265f
#define FPS 24.f /* hudmenu.gfx frame rate: every clip timeline below is in these frames */

static struct {
    const u8 *base;
    u32 size;
    const OskHudFile *hdr;
    const OskHudImage *images;
    const OskHudSprite *sprites;
    const OskHudFont *fonts;
    const OskHudGlyph *glyphs;
    const OskHudKern *kern;
    u32 kern_count;
} A;

/* ---- hud.osk of 1.5.0 made from the Special Edition: its button pictures have twice the size, and Survival Mode's loss, a red bar,
 * lay over health, magicka and stamina, full and empty alike. Both are put right here, so nobody has to convert again. */
static OskHudSprite *mend_sprite(u8 *file, const char *name) {
    const OskHudFile *h = (const OskHudFile *)(const void *)file;
    OskHudSprite *sp = (OskHudSprite *)(void *)(file + h->sprites_off);
    for (u32 i = 0; i < h->sprite_count; i++)
        if (!strncmp(sp[i].name, name, OSK_HUD_NAME_LEN)) return &sp[i];
    return NULL;
}
static u8 *mend_px(u8 *file, const OskHudSprite *s, u32 x, u32 y) { /* NULL: not in an RGBA picture */
    const OskHudFile *h = (const OskHudFile *)(const void *)file;
    const OskHudImage *im = (const OskHudImage *)(const void *)(file + h->images_off) + s->image;
    if (im->format != OSK_HUD_IMG_RGBA8 || s->u + x >= im->width || s->v + y >= im->height) return NULL;
    return file + im->data_off + (((size_t)s->v + y) * im->width + s->u + x) * 4u;
}
static int mend_red(const u8 *p) { return p && p[3] > 150 && p[0] > 60 && p[0] > p[1] * 2 && p[0] > p[2] * 2; }
static void mend_button(u8 *file, OskHudSprite *s) {
    const u32 w = s->w / 2u, h = s->h / 2u;
    if (!mend_px(file, s, 0, 0) || !mend_px(file, s, s->w - 1u, s->h - 1u)) return;
    for (u32 y = 0; y < h; y++)
        for (u32 x = 0; x < w; x++) {
            u32 sum[4] = {0, 0, 0, 0};
            for (u32 k = 0; k < 4; k++) {
                const u8 *p = mend_px(file, s, x * 2u + (k & 1u), y * 2u + (k >> 1));
                for (u32 c = 0; c < 3; c++) sum[c] += (u32)p[c] * p[3];
                sum[3] += p[3];
            }
            u8 *o = mend_px(file, s, x, y); /* (never ahead of what is still to be read) */
            for (u32 c = 0; c < 3; c++) o[c] = (u8)(sum[3] ? sum[c] / sum[3] : 0u);
            o[3] = (u8)((sum[3] + 2u) / 4u);
        }
    s->w = (u16)w, s->h = (u16)h;
}
static void mend_meter(u8 *file, const char *name, const u8 left[3], const u8 middle[3], const u8 right[3]) {
    char n[OSK_HUD_NAME_LEN];
    snprintf(n, sizeof n, "%s_full", name);
    const OskHudSprite *full = mend_sprite(file, n);
    snprintf(n, sizeof n, "%s_empty", name);
    const OskHudSprite *empty = mend_sprite(file, n);
    if (!full || !empty || full->w != empty->w || full->h < 13 || empty->h < 13 || !mend_red(mend_px(file, empty, empty->w / 4u, 8))) return;
    static const u8 k_light[9] = {0, 0, 0, 0, 13, 14, 28, 36, 51}, k_dim[9] = {225, 217, 238, 255, 255, 255, 255, 255, 255}; /* of 255, from the top down */
    u32 x0 = (u32)full->fill_x0;
    const u32 x1 = (u32)full->fill_x1;
    if (x0 && mend_red(mend_px(file, empty, x0 - 1u, 8))) x0--;
    for (u32 y = 4; y < 13; y++)
        for (u32 x = x0; x < x1 && x < full->w; x++) {
            u8 *f = mend_px(file, full, x, y), *e = mend_px(file, empty, x, y);
            if (!f || !e) return;
            const f32 t = x1 > x0 + 1u ? 2.f * (f32)(x - x0) / (f32)(x1 - x0 - 1u) : 0.f;
            const u8 *a = t < 1.f ? left : middle, *b = t < 1.f ? middle : right;
            const f32 k = t < 1.f ? t : t - 1.f;
            for (u32 c = 0; c < 3; c++) {
                const f32 v = ((f32)a[c] + ((f32)b[c] - (f32)a[c]) * k) * (f32)k_dim[y - 4u] / 255.f;
                f[c] = (u8)(v + (255.f - v) * (f32)k_light[y - 4u] / 255.f + 0.5f);
            }
            e[0] = 35, e[1] = 31, e[2] = 32, e[3] = 153;
        }
}
void osk_hud_mend_art(void *file, u32 size) {
    if (osk_hud_set_art(file, size)) return;
    u8 *b = (u8 *)file;
    const OskHudFile *h = (const OskHudFile *)file;
    OskHudSprite *sp = (OskHudSprite *)(void *)(b + h->sprites_off);
    const OskHudSprite *cross = mend_sprite(b, "btn_PS3_A");
    if (cross && cross->h == 48)
        for (u32 i = 0; i < h->sprite_count; i++)
            if (!strncmp(sp[i].name, "btn_PS3_", 8) && sp[i].h == 48) mend_button(b, &sp[i]);
    static const u8 k_meter[3][3][3] = {{{95, 25, 25}, {216, 30, 30}, {93, 25, 25}}, {{12, 4, 76}, {25, 37, 157}, {39, 73, 211}}, {{50, 151, 100}, {25, 99, 49}, {3, 41, 4}}};
    mend_meter(b, "health", k_meter[0][0], k_meter[0][1], k_meter[0][2]);
    mend_meter(b, "magicka", k_meter[1][0], k_meter[1][1], k_meter[1][2]);
    mend_meter(b, "stamina", k_meter[2][0], k_meter[2][1], k_meter[2][2]);
}

int osk_hud_set_art(const void *file, u32 size) {
    memset(&A, 0, sizeof A);
    if (!file) return 0;
    const OskHudFile *h = (const OskHudFile *)file;
    if (size < sizeof *h || h->magic != OSK_HUD_FILE_MAGIC || h->version != OSK_HUD_FILE_VERSION) return -1;
    if ((u64)h->images_off + (u64)h->image_count * sizeof(OskHudImage) > size ||
        (u64)h->sprites_off + (u64)h->sprite_count * sizeof(OskHudSprite) > size ||
        (u64)h->fonts_off + (u64)h->font_count * sizeof(OskHudFont) > size ||
        (u64)h->glyphs_off + (u64)h->glyph_count * sizeof(OskHudGlyph) > size ||
        (h->kern_count && (u64)h->kern_off + (u64)h->kern_count * sizeof(OskHudKern) > size))
        return -1;
    const OskHudImage *im = (const OskHudImage *)((const u8 *)file + h->images_off);
    for (u32 i = 0; i < h->image_count; i++) {
        u64 need = (u64)im[i].width * im[i].height * (im[i].format == OSK_HUD_IMG_A8 ? 1u : 4u);
        if (im[i].data_size < need || (u64)im[i].data_off + im[i].data_size > size) return -1;
    }
    const OskHudFont *f = (const OskHudFont *)((const u8 *)file + h->fonts_off);
    for (u32 i = 0; i < h->font_count; i++)
        if ((u64)f[i].first_glyph + f[i].glyph_count > h->glyph_count || f[i].image >= h->image_count) return -1;
    const OskHudSprite *sp = (const OskHudSprite *)((const u8 *)file + h->sprites_off);
    for (u32 i = 0; i < h->sprite_count; i++)
        if (sp[i].image >= h->image_count) return -1;
    A.base = (const u8 *)file;
    A.size = size;
    A.hdr = h;
    A.images = im;
    A.sprites = sp;
    A.fonts = f;
    A.glyphs = (const OskHudGlyph *)((const u8 *)file + h->glyphs_off);
    A.kern = h->kern_count ? (const OskHudKern *)((const u8 *)file + h->kern_off) : NULL;
    A.kern_count = h->kern_count;
    return 0;
}

const void *osk_hud_art(void) { return A.base; }
u32 osk_hud_art_size(void) { return A.hdr ? A.size : 0u; }

int hud_art_active(void) { return A.hdr != NULL; }

static const OskHudSprite *sprite(const char *name) {
    /* sorted by name (osk-hud bake): binary search; no art loaded (or unloaded): nothing to find */
    if (!A.hdr || !A.sprites) return NULL;
    u32 lo = 0, hi = A.hdr->sprite_count;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        int c = strncmp(A.sprites[mid].name, name, OSK_HUD_NAME_LEN);
        if (c == 0) return &A.sprites[mid];
        if (c < 0) lo = mid + 1;
        else hi = mid;
    }
    return NULL;
}

static f32 stage_scale(void) { return A.hdr && A.hdr->stage_scale > 0.f ? A.hdr->stage_scale : 0.75f; }

/* Issue #4: the player's HUD and subtitle sizes (Settings > Display), 1 = the original's. */
static f32 s_hud_scale = 1.f, s_sub_scale = 1.f;
#define HUD_METER_SCALE_MAX 1.3f /* magicka / health / stamina meet above this */
static f32 clampf(f32 v, f32 lo, f32 hi) { return v < lo ? lo : v > hi ? hi : v; }
void osk_hud_set_scale(f32 hud, f32 subtitles) {
    s_hud_scale = hud == hud ? clampf(hud, 1.f, OSK_HUD_SCALE_MAX) : 1.f;
    s_sub_scale = subtitles == subtitles ? clampf(subtitles, 1.f, OSK_HUD_SUBTITLE_SCALE_MAX) : 1.f;
}
/* Scales the quads appended since `i0` by `k` about the screen point (px, py): an element group grows from the
 * edge / corner the original locks it to. */
static void grow(OskHudList *o, u32 i0, f32 px, f32 py, f32 k) {
    if (k == 1.f) return;
    for (u32 i = i0; i < o->quad_count; i++) {
        OskHudQuad *q = &o->quads[i];
        q->x = px + (q->x - px) * k, q->y = py + (q->y - py) * k;
        q->w *= k, q->h *= k;
    }
}

static const OskHudFont *font(const char *sym, f32 px) {
    const OskHudFont *best = NULL;
    f32 bd = 1e9f;
    for (u32 i = 0; A.hdr && i < A.hdr->font_count; i++) {
        const OskHudFont *f = &A.fonts[i];
        f32 d = fabsf((f32)f->size_px - px) + (strncmp(f->name, sym, OSK_HUD_NAME_LEN) ? 100.f : 0.f);
        if (d < bd) {
            bd = d;
            best = f;
        }
    }
    return best;
}

int hud_glyph(const OskHudFont *f, const OskHudGlyph *all, const OskHudImage *images, u32 code, HudGlyph *o) {
    const OskHudGlyph *g = all + f->first_glyph;
    u32 lo = 0, hi = f->glyph_count;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if (g[mid].code < code) lo = mid + 1;
        else hi = mid;
    }
    if (lo < f->glyph_count && g[lo].code == code) {
        const OskHudImage *im = &images[f->image];
        g += lo;
        *o = (HudGlyph){g->advance_q4 / 16.f, g->x_off, g->y_off, g->w, g->h, (f32)g->u / im->width, (f32)g->v / im->height,
                        ((f32)g->u + g->w) / im->width, ((f32)g->v + g->h) / im->height, f->image};
        return 1;
    }
    OskLetterPic p;
    if (!osk_letters_get(code, f->size_px, f->size_px, &p)) return 0;
    *o = (HudGlyph){p.advance, p.x, p.y, p.w, p.h, p.u0, p.v0, p.u1, p.v1, OSK_HUD_LETTERS | (u32)p.image};
    return 1;
}
void hud_glyph_quad(OskHudList *o, const HudGlyph *g, u32 image_base, f32 x, f32 y, u32 rgba) {
    if (o->quad_count >= OSK_HUD_MAX_QUADS || g->w <= 0.f || g->h <= 0.f || !(rgba >> 24)) return;
    o->quads[o->quad_count++] = (OskHudQuad){x, y, g->w, g->h, g->u0, g->v0, g->u1, g->v1, rgba, g->image & OSK_HUD_LETTERS ? g->image : image_base + g->image};
}
static int glyph(const OskHudFont *f, u32 code, HudGlyph *g) { return hud_glyph(f, A.glyphs, A.images, code, g); }

/* Kerning between `l` and `r` in font `f` (screen px), 0 when none. */
static f32 kerning(const OskHudFont *f, u32 l, u32 r) {
    if (!A.kern) return 0.f;
    u16 fi = (u16)(f - A.fonts);
    u32 lo = 0, hi = A.kern_count;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        const OskHudKern *k = &A.kern[mid];
        int c = k->font != fi ? (k->font < fi ? -1 : 1) : k->left != l ? (k->left < l ? -1 : 1) : k->right != r ? (k->right < r ? -1 : 1) : 0;
        if (c == 0) return k->adjust_q4 / 16.f;
        if (c < 0) lo = mid + 1;
        else hi = mid;
    }
    return 0.f;
}

static void quad(OskHudList *o, u32 image, f32 x, f32 y, f32 w, f32 h, f32 u, f32 v, f32 uw, f32 vh, u32 rgba) {
    if (o->quad_count >= OSK_HUD_MAX_QUADS || w <= 0.f || h <= 0.f || !(rgba >> 24)) return;
    const OskHudImage *im = &A.images[image];
    OskHudQuad *q = &o->quads[o->quad_count++];
    q->x = x, q->y = y, q->w = w, q->h = h;
    q->u0 = u / im->width, q->v0 = v / im->height;
    q->u1 = (u + uw) / im->width, q->v1 = (v + vh) / im->height;
    q->rgba = rgba, q->image = image;
}

static f32 clamp01(f32 v) { return v < 0.f ? 0.f : v > 1.f ? 1.f : v; }

static u32 alpha_mul(u32 rgba, f32 a) {
    a = clamp01(a);
    return (rgba & 0x00FFFFFFu) | ((u32)((f32)(rgba >> 24) * a + 0.5f) << 24);
}

/* Draws sprite `s` (or its horizontal sub-span [sx0, sx1) in sprite pixels) at its layout position + offset. */
static void spr(OskHudList *o, const OskHudSprite *s, f32 dx, f32 dy, f32 sx0, f32 sx1, f32 alpha) {
    if (!s || !s->w || alpha <= 0.004f) return;
    if (sx0 < 0.f) sx0 = 0.f;
    if (sx1 > s->w) sx1 = s->w;
    if (sx1 <= sx0) return;
    quad(o, s->image, s->x + dx + sx0, s->y + dy, sx1 - sx0, s->h, s->u + sx0, s->v, sx1 - sx0, s->h,
         alpha_mul(0xFFFFFFFFu, alpha));
}

static void spr_full(OskHudList *o, const OskHudSprite *s, f32 alpha) { if (s) spr(o, s, 0, 0, 0, s->w, alpha); }

/* ---- text: Flash layout (2 stage px gutter, baseline = top + gutter + ascent), letterSpacing after every glyph,
 * kerning pairs when the field has kerning="1" */
typedef struct TextStyle {
    const OskHudFont *f;
    f32 spacing; /* screen px */
    int kern;
    int shadow; /* the field's DropShadowFilter (subtitles, the activation prompt): see run_shadow */
    u32 head; /* so many bytes of the run are in grey: a subtitle's speaker (iSubtitleSpeakerNameColor) */
} TextStyle;

static f32 run_width(const TextStyle *ts, const char *s, u32 n) {
    f32 w = 0.f;
    u32 prev = 0;
    for (const char *e = n == 0xFFFFFFFFu ? NULL : s + n; *s && (!e || s < e);) {
        const u32 c = osk_utf8_next(&s);
        HudGlyph g;
        if (!glyph(ts->f, c, &g)) continue;
        if (prev && ts->kern) w += kerning(ts->f, prev, c);
        w += g.advance + ts->spacing;
        prev = c;
    }
    return w;
}

static void run_draw(OskHudList *o, const TextStyle *ts, f32 pen, f32 base, u32 rgba, const char *s, u32 n) {
    u32 prev = 0;
    const char *head = s + ts->head;
    for (const char *e = n == 0xFFFFFFFFu ? NULL : s + n; *s && (!e || s < e);) {
        const u32 col = s < head ? (rgba & 0xFF000000u) | 0x888888u : rgba, c = osk_utf8_next(&s);
        HudGlyph g;
        if (!glyph(ts->f, c, &g)) continue;
        if (prev && ts->kern) pen += kerning(ts->f, prev, c);
        hud_glyph_quad(o, &g, 0, floorf(pen + 0.5f) + g.x, base + g.y, col);
        pen += g.advance + ts->spacing;
        prev = c;
    }
}

/* The DropShadowFilter hudmenu.gfx puts on SubtitleTextHolder.textField and the RolloverName / RolloverInfo fields:
 * black, distance 2 stage px at 41 degrees (+1.5, +1.3), blur 2 stage px, strength 1.5. Drawn as two black copies
 * of the run half a blur apart around the offset (the glyph atlas is bilinear, so the copies blend into a soft edge;
 * their overlap is about the filter's strength-boosted core). Same glyph atlas as the text: no extra draw. */
static void run_shadow(OskHudList *o, const TextStyle *ts, f32 pen, f32 base, u32 rgba, const char *s, u32 n) {
    const f32 k = stage_scale(), dx = 1.5f * k, dy = 1.3f * k, b = 0.5f * k;
    const u32 col = alpha_mul(0xFF000000u, (f32)(rgba >> 24) / 255.f * 0.62f);
    if (o->quad_count + 3u * n > OSK_HUD_MAX_QUADS) return; /* no room for the run and its shadow: the text first */
    for (int i = -1; i <= 1; i += 2) {
        const f32 ox = dx + b * (f32)i, oy = dy + b * (f32)i;
        u32 prev = 0;
        f32 p = pen; /* the text's own pen (run_draw), each glyph moved by the offset */
        for (const char *t = s, *e = n == 0xFFFFFFFFu ? NULL : s + n; *t && (!e || t < e);) {
            const u32 c = osk_utf8_next(&t);
            HudGlyph g;
            if (!glyph(ts->f, c, &g)) continue;
            if (prev && ts->kern) p += kerning(ts->f, prev, c);
            hud_glyph_quad(o, &g, 0, floorf(p + 0.5f) + ox + g.x, base + oy + g.y, col);
            p += g.advance + ts->spacing;
            prev = c;
        }
    }
}

f32 osk_hud_text_width(const char *fname, f32 px, const char *s) {
    if (!A.hdr || !s) return 0.f;
    TextStyle ts = {font(fname, px), 0.f, 0, 0};
    return ts.f ? run_width(&ts, s, 0xFFFFFFFFu) : 0.f;
}

/* One line in box (x, y, w): align 0 left, 1 right, 2 centre. Returns the x of the first glyph's pen. */
static f32 line_box(OskHudList *o, const TextStyle *ts, f32 x, f32 y, f32 w, int align, u32 rgba, const char *s, u32 n) {
    if (!s || !*s || !ts->f) return x;
    f32 tw = run_width(ts, s, n);
    f32 pen = x + 1.5f;
    if (align == 1) pen = x + w - 1.5f - tw;
    if (align == 2) pen = x + (w - tw) * 0.5f;
    pen = floorf(pen + 0.5f);
    f32 base = floorf(y + 1.5f + ts->f->ascent + 0.5f);
    if (ts->shadow) run_shadow(o, ts, pen, base, rgba, s, n);
    run_draw(o, ts, pen, base, rgba, s, n);
    return pen;
}

static f32 text_box(OskHudList *o, const char *fname, f32 px, f32 x, f32 y, f32 w, int align, u32 rgba, const char *s) {
    TextStyle ts = {font(fname, px), 0.f, 0, 0};
    return s ? line_box(o, &ts, x, y, w, align, rgba, s, (u32)strlen(s)) : x;
}

int osk_hud_text(OskHudList *o, const char *fname, f32 px, f32 x, f32 y, f32 w, int align, u32 rgba, const char *s) {
    if (!A.hdr) return -1;
    text_box(o, fname, px, x, y, w, align, rgba, s);
    return 0;
}

#define MEDIUM "$EverywhereMediumFont"
#define BOLD "$EverywhereBoldFont"

/* The style of a baked text anchor (font size, letterSpacing, kerning); px_override > 0 picks another size. */
static TextStyle anchor_style(const OskHudSprite *a, const char *fname, f32 px_override) {
    TextStyle ts;
    ts.f = font(fname, px_override > 0.f ? px_override : a->aux[2]);
    ts.spacing = isfinite(a->fill_x1) ? a->fill_x1 : 0.f;
    ts.kern = (a->flags & OSK_HUD_SPRITE_KERN) != 0;
    ts.shadow = 0;
    ts.head = 0;
    return ts;
}

static u32 anchor_colour(const OskHudSprite *a, u32 rgba_override, f32 alpha) {
    u32 col;
    memcpy(&col, &a->fill_x0, 4);
    if (rgba_override) col = rgba_override;
    return alpha_mul(col, alpha);
}

static f32 text_anchor_at(OskHudList *o, const OskHudSprite *a, const char *fname, u32 rgba_override, f32 alpha, f32 dy,
                          const char *s) {
    if (!a || !s || !*s) return 0.f;
    TextStyle ts = anchor_style(a, fname, 0.f);
    return line_box(o, &ts, a->x, a->y + dy, a->aux[0], (int)a->aux[3], anchor_colour(a, rgba_override, alpha), s, (u32)strlen(s));
}

static void text_anchor(OskHudList *o, const char *anchor, const char *fname, u32 rgba_override, f32 alpha, const char *s) {
    text_anchor_at(o, sprite(anchor), fname, rgba_override, alpha, 0.f, s);
}

/* Word wrap of `s` into the anchor box width: returns the line lengths (max `cap` lines). */
static u32 wrap_lines(const TextStyle *ts, f32 maxw, const char *s, const char **start, u32 *len, u32 cap) {
    u32 lines = 0;
    while (*s && lines < cap) {
        u32 n = 0, cut = 0, prev = 0, last = 0;
        f32 w = 0.f; /* run_width(s, n + 1), accumulated (linear in the line length) */
        while (s[n] && s[n] != '\n') {
            const char *next = s + n;
            const u32 c = osk_utf8_next(&next);
            if (hud_break(last, c)) cut = n;
            last = c;
            HudGlyph g;
            if (glyph(ts->f, c, &g)) {
                if (prev && ts->kern) w += kerning(ts->f, prev, c);
                w += g.advance + ts->spacing;
                prev = c;
            }
            if (n && w > maxw) break;
            n = (u32)(next - s);
        }
        if (s[n] && s[n] != '\n' && cut) n = cut;
        start[lines] = s;
        len[lines++] = n;
        s = hud_line_start(s + n);
    }
    return lines;
}

int osk_hud_anchor_text(OskHudList *o, const char *anchor, u32 rgba, const char *s) {
    if (!A.hdr || !sprite(anchor)) return -1;
    text_anchor(o, anchor, MEDIUM, rgba, 1.f, s);
    return 0;
}

int osk_hud_subtitle(OskHudList *o, const char *who, const char *s) {
    const OskHudSprite *a = A.hdr ? sprite("text_subtitle") : NULL;
    if (!a) return -1;
    if (!s || !*s) return 0;
    char named[640];
    u32 nwho = who && *who ? (u32)snprintf(named, sizeof named, "%s: %s", who, s) : 0u;
    if (nwho) nwho = (u32)strlen(who), s = named;
    /* a larger size takes the baked font closest to it (crisp glyphs: 24 px at 1.5), the rest is a scale of the
     * block about its bottom centre; the box widens with it, up to 760 px (longer lines are hard to follow) */
    const f32 want = a->aux[2] * s_sub_scale;
    TextStyle ts = anchor_style(a, MEDIUM, s_sub_scale > 1.f ? want : 0.f);
    if (!ts.f) return -1;
    ts.shadow = 1;
    const f32 k = s_sub_scale > 1.f ? want / (f32)ts.f->size_px : 1.f;
    const f32 cx = a->x + a->aux[0] * 0.5f, bottom = a->y + a->aux[1];
    const f32 bw = fminf(a->aux[0] * s_sub_scale, 760.f) / k, bx = cx - bw * 0.5f;
    const char *st[8];
    u32 ln[8];
    u32 n = wrap_lines(&ts, bw - 4.f * stage_scale(), s, st, ln, 8);
    /* verticalAutoSize "bottom": the field keeps its bottom edge and grows upwards (2 stage px gutters) */
    f32 lh = ts.f->line_height;
    f32 y = bottom - 4.f * stage_scale() - lh * (f32)n;
    u32 col = anchor_colour(a, 0, 1.f);
    const u32 i0 = o->quad_count;
    for (u32 j = 0; j < n; j++) {
        ts.head = j ? 0u : nwho;
        line_box(o, &ts, bx, y + lh * (f32)j, bw, (int)a->aux[3], col, st[j], ln[j]);
    }
    grow(o, i0, cx, bottom, k);
    return (int)n;
}

/* ---- quest updates / skill increases (HUDMenu QuestNotification, timings from the clips' timelines):
 * - title: AnimatedLetter.ShowQuestUpdate lays the letters out centred on QuestUpdateBaseInstance (letter width = line
 *   metrics width of the 55 px letter field - 5, spaces 15 stage px; first letter clip at -W/2 - EndPosition 104) and
 *   starts one AnimatedLetter per frame. The letter clips are scaled ~0.56 while the spacing uses the unscaled widths,
 *   which gives the original's wide letter spacing; each plays 65 frames: alpha 0 -> 1 over 15, hold, FadeOut at
 *   frame 50 -> 0 at 65.
 * - objectives (after the title's letters are gone): ObjectiveLine OutToPositionOne slides up 84.2 stage px while
 *   fading in over 24 frames, holds to frame 115, then PostionOneToOut fades out over 10 frames. Lines two and three
 *   rest 27.5 / 55 stage px lower (PositionTwo / PositionThree).
 * - skill increase (SKILL_LEVEL_UPDATE): the title, and LevelMeterBaseInstance FadeIn (16 frames); from frame 16 the
 *   UniformTimeMeter fills start -> end in 48 steps of a 30 ms interval; KillLevelUpMeter runs every second and, once
 *   the letters are gone, either shows the "LEVEL UP" title (player levelled; level number + 1) or plays FadeOut
 *   (frames 17..32). */
#define LETTER_FRAMES 65.f
#define DRAGON_FRAMES 100.f /* AnimatedLetterDragon: FadeOut at frame 85 */
#define OBJ_FRAMES 126.f

static f32 letter_alpha(f32 f, f32 frames) {
    if (f < 0.f || f >= frames - 1.f) return 0.f;
    if (f < 15.f) return f / 15.f;
    if (f < frames - 16.f) return 1.f;
    return 1.f - (f - frames + 16.f) / 15.f;
}

static f32 letters_frames(const char *t, f32 frames) {
    u32 n = 0;
    while (*t) osk_utf8_next(&t), n++;
    return n ? (f32)n - 1.f + frames : 0.f;
}
static f32 title_frames(const char *t) { return letters_frames(t, LETTER_FRAMES); }

/* AnimatedLetter.ShowQuestUpdate / ShowLetter: `px` the letter field's size, `end` its EndPosition, `at` the authored clip's
 * place, stage px */
static void note_letters(OskHudList *o, const char *anchor, const char *face, f32 px, f32 end, f32 at, f32 frames, const char *title, f32 frame) {
    const OskHudSprite *L = sprite(anchor);
    const OskHudFont *f = L ? font(face, L->aux[2]) : NULL;
    if (!f) return;
    const f32 sc = stage_scale();
    u32 n = 0, up[OSK_HUD_TEXT_LEN * 2];
    for (const char *t = title; *t && n < OSK_ARRAY_COUNT(up);) up[n++] = osk_letter_upper(osk_utf8_next(&t));
    f32 w[OSK_HUD_TEXT_LEN * 2], total = 0.f;
    for (u32 k = 0; k < n; k++) {
        HudGlyph g;
        f32 adv = glyph(f, up[k], &g) && f->size_px > 0.f ? g.advance * px / f->size_px : 0.f; /* at the field's size */
        w[k] = (up[k] == ' ' || adv <= 0.f) ? 15.f : adv - 5.f;
        total += w[k];
    }
    f32 cx = -0.5f * total - end; /* stage px in QuestUpdateBaseInstance */
    for (u32 k = 0; k < n; k++) {
        if (k) cx += 0.5f * (w[k - 1] + w[k]);
        f32 a = letter_alpha(frame - (f32)k, frames);
        if (a <= 0.f || up[k] == ' ') continue;
        char one[5];
        one[osk_utf8_put(one, up[k])] = 0;
        text_box(o, face, L->aux[2], L->x + (cx - at) * sc, L->y, L->aux[0], (int)L->aux[3], alpha_mul(0xFFFFFFFFu, a), one);
    }
}
static void note_title(OskHudList *o, const char *title, f32 frame) {
    note_letters(o, "text_quest_letter", MEDIUM, 55.f, 104.f, -23.f, LETTER_FRAMES, title, frame);
}

static void note_objectives(OskHudList *o, const OskHudNote *nt, f32 frame) {
    const OskHudSprite *T = sprite("text_objective");
    if (!T || frame < 0.f || frame >= OBJ_FRAMES) return;
    const f32 sc = stage_scale();
    f32 a = frame < 24.f ? frame / 24.f : frame < 116.f ? 1.f : 1.f - (frame - 116.f) / 10.f;
    f32 dy = frame < 24.f ? 84.2f * (1.f - frame / 24.f) : 0.f;
    for (u32 k = 0; k < nt->obj_count; k++) text_anchor_at(o, T, MEDIUM, 0xFFFFFFFFu, a, (dy + 27.5f * (f32)k) * sc, nt->obj[k]);
}

/* Level meter (LevelMeterBaseInstance): fade frame lf (0..16 in, 17..32 out), fill 0..1, level number. */
static void level_meter(OskHudList *o, f32 lf, f32 fill, u32 level) {
    f32 a = lf < 16.f ? lf / 16.f : lf <= 17.f ? 1.f : 1.f - (lf - 17.f) / 15.f;
    if (a <= 0.f) return;
    const OskHudSprite *e = sprite("level_empty"), *f = sprite("level_full");
    if (e && f) {
        spr_full(o, e, a);
        f32 x0 = f->fill_x0, x1 = f->fill_x0 + (f->fill_x1 - f->fill_x0) * clamp01(fill);
        spr(o, f, 0, 0, x0, x1, a);
    }
    spr_full(o, sprite("level_label"), a);
    char num[12];
    snprintf(num, sizeof num, "%u", (unsigned)level);
    text_anchor_at(o, sprite("text_level"), MEDIUM, 0, a, 0.f, num);
}

/* Skill note timeline at note frame F; returns 0 when finished. */
static int skill_note(OskHudList *o, const OskHudNote *nt, f32 F) {
    f32 tf = title_frames(nt->title);
    int leveled = nt->end >= 0.999f;
    /* KillLevelUpMeter ticks every 24 frames (1 s); the first one after the letters are gone acts */
    f32 k1 = ceilf((tf > 0.f ? tf : 1.f) / FPS) * FPS;
    f32 lvl_tf = leveled ? title_frames("LEVEL UP") : 0.f;
    f32 k2 = leveled ? ceilf((k1 + lvl_tf) / FPS) * FPS : k1;
    if (F >= k2 + 16.f) return 0;
    if (F < tf) note_title(o, nt->title, F);
    if (leveled && F >= k1 && F < k1 + lvl_tf) note_title(o, "LEVEL UP", F - k1);
    f32 lf = F < 16.f ? F : F < k2 ? 16.f : 17.f + (F - k2);
    f32 steps = F > 16.f ? (F - 16.f) / FPS / 0.030f : 0.f; /* 30 ms interval, 48 steps */
    f32 fill = nt->start + (nt->end - nt->start) * clamp01(steps / 48.f);
    if (fill > 1.f) fill = 1.f;
    level_meter(o, lf, fill, nt->level + (leveled && F >= k1 ? 1u : 0u));
    return 1;
}

static void quest_notes(OskHud *h, f32 dt, OskHudList *o) {
    while (h->note_count) {
        const OskHudNote *nt = &h->notes[0];
        f32 frame = h->note_t * FPS;
        int live;
        if (nt->kind == 1) {
            live = skill_note(o, nt, frame);
        } else {
            const f32 tf = title_frames(nt->title);
            const f32 df = letters_frames(nt->dragon, DRAGON_FRAMES);
            if (frame < df) note_letters(o, "text_dragon_letter", "$DragonFont", 64.f, 128.f, -42.7f, DRAGON_FRAMES, nt->dragon, frame);
            const f32 end = (df > tf ? df : tf) + (nt->obj_count ? OBJ_FRAMES : 0.f);
            live = frame < end;
            if (live) {
                if (frame < tf) note_title(o, nt->title, frame);
                else note_objectives(o, nt, frame - tf);
            }
        }
        if (live) {
            h->note_t += dt;
            return;
        }
        memmove(&h->notes[0], &h->notes[1], sizeof h->notes[0] * (h->note_count - 1));
        h->note_count--;
        h->note_t = 0.f;
    }
}

int osk_hud_quest_update(OskHud *h, const char *quest_name, const char *status, const char *const *objectives,
                         u32 objective_count) {
    int has_title = quest_name && *quest_name;
    if (!has_title && !objective_count) return 0;
    OskHudNote *nt = NULL;
    if (!has_title && h->note_count) { /* objectives-only: join the last queued note that has room (not one on screen) */
        OskHudNote *last = &h->notes[h->note_count - 1];
        if (last->kind == 0 && (h->note_count > 1 || h->note_t == 0.f) && last->obj_count + objective_count <= OSK_HUD_NOTE_OBJ)
            nt = last;
    }
    if (!nt) {
        if (h->note_count >= OSK_HUD_NOTES) return -1;
        nt = &h->notes[h->note_count++];
        memset(nt, 0, sizeof *nt);
        if (has_title) {
            if (status && *status) snprintf(nt->title, sizeof nt->title, "%s: %s", status, quest_name);
            else snprintf(nt->title, sizeof nt->title, "%s", quest_name);
        }
    }
    for (u32 k = 0; k < objective_count && nt->obj_count < OSK_HUD_NOTE_OBJ; k++)
        if (objectives[k] && *objectives[k]) snprintf(nt->obj[nt->obj_count++], sizeof nt->obj[0], "%s", objectives[k]);
    return 0;
}

int osk_hud_shout_update(OskHud *h, const char *shout, const char *word) {
    const int r = osk_hud_quest_update(h, shout, NULL, NULL, 0);
    if (!r && h->note_count && word) snprintf(h->notes[h->note_count - 1].dragon, sizeof h->notes[0].dragon, "%s", word);
    return r;
}

int osk_hud_skill_update(OskHud *h, const char *title, u32 level, f32 start, f32 end) {
    if (h->note_count >= OSK_HUD_NOTES) return -1;
    OskHudNote *nt = &h->notes[h->note_count++];
    memset(nt, 0, sizeof *nt);
    nt->kind = 1;
    snprintf(nt->title, sizeof nt->title, "%s", title ? title : "");
    nt->level = (u16)level;
    nt->start = clamp01(start);
    nt->end = end < 0.f ? 0.f : end;
    return 0;
}

/* ---- top-left messages (Messages.as, MAX_SHOWN 4, Y_SPACING 15 frames x 2 stage px, END_ANIM_FRAME 80; MessageText
 * clip: 0..13 fade in then stop, FadeOut 14..79: hold to 72, fade over 73..79) */
static void (*s_said)(const char *);
void osk_hud_on_message(void (*said)(const char *)) { s_said = said; }
int osk_hud_message(OskHud *h, const char *text) {
    if (s_said && text && *text) s_said(text);
    if (!text || !*text || h->msg_qn >= OSK_HUD_MSG_QUEUE) return -1;
    OskHudMsg *m = &h->msg_q[h->msg_qn++];
    memset(m, 0, sizeof *m);
    snprintf(m->text, sizeof m->text, "%s", text);
    return 0;
}

static f32 msg_alpha(f32 f) {
    if (f < 13.f) return f / 13.f;
    if (f < 72.f) return 1.f;
    return (79.f - f) / 7.f;
}

static void messages_step(OskHud *h) { /* one 24 fps frame of HUDMenu.onEnterFrame -> Messages.Update */
    int queued = h->msg_qn > 0;
    if (queued && !h->msg_animating && h->msg_shown_n < OSK_HUD_MSG_SHOWN) {
        h->msg_shown[h->msg_shown_n++] = h->msg_q[0];
        memmove(&h->msg_q[0], &h->msg_q[1], sizeof h->msg_q[0] * (h->msg_qn - 1));
        h->msg_qn--;
        h->msg_animating = 1;
        h->msg_spacing = 0.f;
    }
    for (u32 i = 0; i < h->msg_shown_n;) {
        if (h->msg_shown[i].frame >= 79.f) {
            memmove(&h->msg_shown[i], &h->msg_shown[i + 1], sizeof h->msg_shown[0] * (h->msg_shown_n - i - 1));
            h->msg_shown_n--;
            h->msg_animating = 0;
            h->msg_spacing = 16.f;
        } else {
            i++;
        }
    }
    if (!queued && !h->msg_animating && h->msg_shown_n) {
        h->msg_animating = 1;
        h->msg_spacing = 16.f; /* no slide: animating until the oldest is gone */
        h->msg_shown[0].fading = 1;
        if (h->msg_shown[0].frame < 14.f) h->msg_shown[0].frame = 14.f;
    }
    /* the block's onEnterFrame: slide the older messages down 2 px per frame for 15 frames */
    if (h->msg_spacing < 15.f) {
        for (u32 i = 0; i + 1 < h->msg_shown_n; i++) h->msg_shown[i].y += 2.f;
        h->msg_spacing += 1.f;
        if (h->msg_spacing >= 15.f) {
            h->msg_animating = 0;
            if (h->msg_qn && h->msg_shown_n == OSK_HUD_MSG_SHOWN && !h->msg_shown[0].fading) {
                h->msg_shown[0].fading = 1;
                if (h->msg_shown[0].frame < 14.f) h->msg_shown[0].frame = 14.f;
            }
        }
    }
    /* clip timelines */
    for (u32 i = 0; i < h->msg_shown_n; i++) {
        OskHudMsg *m = &h->msg_shown[i];
        if (m->fading) m->frame = m->frame + 1.f > 79.f ? 79.f : m->frame + 1.f;
        else if (m->frame < 13.f) m->frame += 1.f;
    }
}

static void messages(OskHud *h, f32 dt, OskHudList *o, f32 *acc) {
    for (*acc += dt * FPS; *acc >= 1.f; *acc -= 1.f) messages_step(h);
    const OskHudSprite *a = sprite("text_message");
    if (!a) return;
    for (u32 i = 0; i < h->msg_shown_n; i++)
        text_anchor_at(o, a, MEDIUM, 0, msg_alpha(h->msg_shown[i].frame), h->msg_shown[i].y * stage_scale(), h->msg_shown[i].text);
}

/* top-left messages, grown from the corner they are locked to */
static void messages_at(OskHud *h, f32 dt, OskHudList *o) {
    const u32 i0 = o->quad_count;
    const OskHudSprite *a = sprite("text_messages");
    messages(h, dt, o, &h->msg_acc);
    if (a) grow(o, i0, a->x, a->y, s_hud_scale);
}
void osk_hud_messages(OskHud *h, f32 dt, OskHudList *o) { messages_at(h, dt, o); }

static f32 wrap_pi(f32 a) {
    while (a > PI_F) a -= 2.f * PI_F;
    while (a < -PI_F) a += 2.f * PI_F;
    return a;
}

/* Meter: empty art, then the fill span of the full art for `frac`. */
static void meter(OskHudList *o, const char *name, f32 frac, f32 alpha) {
    char n0[OSK_HUD_NAME_LEN], n1[OSK_HUD_NAME_LEN];
    snprintf(n0, sizeof n0, "%s_empty", name);
    snprintf(n1, sizeof n1, "%s_full", name);
    const OskHudSprite *e = sprite(n0), *f = sprite(n1);
    if (!e || !f || alpha <= 0.004f) return;
    frac = clamp01(frac);
    spr_full(o, e, alpha);
    f32 x0 = f->fill_x0, x1 = f->fill_x1, len = (x1 - x0) * frac;
    switch (f->fill_mode) {
    case OSK_HUD_FILL_LEFT: x1 = x0 + len; break;
    case OSK_HUD_FILL_RIGHT: x0 = x1 - len; break;
    case OSK_HUD_FILL_CENTER: {
        f32 c = (x0 + x1) * 0.5f;
        x0 = c - len * 0.5f;
        x1 = c + len * 0.5f;
        break;
    }
    default: break;
    }
    spr(o, f, 0, 0, x0, x1, alpha);
}

/* Survival Mode's loss lies over the meter from the end that empties first: "<Bar>PenaltyMeter_mc" is a second meter that grows
 * against the first. */
static void meter_loss(OskHudList *o, const char *bar, const char *lost, f32 frac, f32 alpha) {
    char n[OSK_HUD_NAME_LEN];
    snprintf(n, sizeof n, "%s_full", bar);
    const OskHudSprite *s = sprite(lost), *f = sprite(n);
    if (!s || !f || frac <= 0.f) return;
    frac = clamp01(frac);
    switch (f->fill_mode) {
    case OSK_HUD_FILL_LEFT: spr(o, s, 0, 0, s->w * (1.f - frac), s->w, alpha); break;
    case OSK_HUD_FILL_RIGHT: spr(o, s, 0, 0, 0, s->w * frac, alpha); break;
    default:
        spr(o, s, 0, 0, 0, s->w * frac * 0.5f, alpha);
        spr(o, s, 0, 0, s->w * (1.f - frac * 0.5f), s->w, alpha);
        break;
    }
}
/* The temperature at the compass's ends (CompassTemperatureHolderInstance): its clip runs by single frames to the one of the
 * level, from fire (1) over warm (20), nothing (40) and cold (60) to freezing (80). */
static void temperature(OskHud *h, const OskHudInput *in, OskHudList *o, f32 frames) {
    static const u8 k_frame[5] = {40, 1, 20, 60, 80};
    const f32 to = k_frame[in->temperature < 5 ? in->temperature : 0];
    if (!in->survival) { h->temp_f = 40.f; return; }
    if (h->temp_f < to) h->temp_f = fminf(to, h->temp_f + frames);
    else h->temp_f = fmaxf(to, h->temp_f - frames);
    const f32 f = h->temp_f;
    spr_full(o, sprite("temp_warm"), f <= 20.f ? clamp01((f - 1.f) / 3.f) : clamp01((40.f - f) / 20.f));
    spr_full(o, sprite("temp_fire"), clamp01((20.f - f) / 19.f));
    spr_full(o, sprite("temp_cold"), f <= 77.f ? clamp01((f - 40.f) / 20.f) : clamp01((80.f - f) / 3.f));
    spr_full(o, sprite("temp_freezing"), clamp01((f - 60.f) / 20.f));
}

/* Components.Meter.Update: the shown percent moves towards the target by FillSpeed 2 / EmptySpeed 3 per frame. */
static f32 ease_pct(f32 cur, f32 target, f32 frames) {
    if (target > cur) return cur + 2.f * frames >= target ? target : cur + 2.f * frames;
    return cur - 3.f * frames <= target ? target : cur - 3.f * frames;
}

void hud_enemy_meter(OskHud *h, const OskHudInput *in, f32 frames) {
    if (!in->enemy_name) {
        h->enemy_last[0] = 0;
        h->enemy_last_ref = 0;
        return;
    }
    const f32 target = clamp01(in->enemy_health) * 100.f;
    /* the name alone will not do: the next bandit's fuller bar would look like this one healing */
    const int other = in->enemy_ref || h->enemy_last_ref ? in->enemy_ref != h->enemy_last_ref
                                                         : strncmp(in->enemy_name, h->enemy_last, sizeof h->enemy_last - 1) != 0;
    if (other) { /* new target: SetPercent (no easing) */
        snprintf(h->enemy_last, sizeof h->enemy_last, "%s", in->enemy_name);
        h->enemy_last_ref = in->enemy_ref;
        h->enemy_pct = target;
    }
    h->enemy_pct = ease_pct(h->enemy_pct, target, frames);
}

/* Meter clip (Health / Magica / Stamina / charge meters, 200 frames): 0..39 fade in, PlayReverse at 199. */
static void meter_anim_feed(OskHud *h, int i) { h->anim_dir[i] = 1; }
static void meter_anim_fadeout(OskHud *h, int i) { /* HUDMenu.FadeOutMeter: from 'Pause' (frame 39) in reverse */
    if (h->anim_f[i] > 39.f) h->anim_f[i] = 39.f;
    if (h->anim_f[i] > 0.f) h->anim_dir[i] = -1;
}
static f32 meter_anim_step(OskHud *h, int i, f32 frames) {
    f32 *f = &h->anim_f[i];
    if (h->anim_dir[i] > 0) {
        *f += frames;
        if (*f >= 199.f) *f = 199.f, h->anim_dir[i] = -1; /* frame 199: PlayReverse() */
    } else if (h->anim_dir[i] < 0) {
        *f -= frames;
        if (*f <= 0.f) *f = 0.f, h->anim_dir[i] = 0;
    }
    return clamp01(*f / 39.f);
}

/* Flash clips: alpha per frame (colour-transform add / 255 + 1) read from hudmenu.gfx */
static const f32 kFlashMagicka[30] = {0, .2f, .4f, .6f, .8f, 1, 1, 1, 1, .835f, .671f, .502f, .337f, .169f, 0,
                                      0, .2f, .4f, .6f, .8f, 1, 1, 1, 1, .835f, .671f, .502f, .337f, .169f, 0};
static const f32 kFlashStamina[30] = {.004f, .149f, .29f, .431f, .576f, .718f, .859f, 1, 1, 1, 1, .753f, .502f, .251f, 0,
                                      .004f, .149f, .29f, .431f, .576f, .718f, .859f, 1, 1, 1, 1, .753f, .502f, .251f, 0};
static const f32 kShoutWarning[26] = {0, .12f, .24f, .36f, .48f, .61f, .73f, .86f, 1, .75f, .5f, .25f, 0,
                                      0, .12f, .24f, .36f, .48f, .61f, .73f, .86f, 1, .75f, .5f, .25f, 0};

static f32 flash_alpha(f32 *fr, const f32 *tab, int n, f32 frames) {
    if (*fr < 0.f) return 0.f;
    int k = (int)*fr;
    f32 a = k < n ? tab[k] : 0.f;
    *fr += frames;
    if (*fr >= (f32)n) *fr = -1.f; /* last frame: gotoLabel("StartFlash") = stop on the invisible first frame */
    return a;
}

static void compass_marker(OskHudList *o, const OskHudSprite *ms, f32 mx, f32 wx0, f32 wx1, f32 alpha, f32 s) {
    if (!ms || !ms->w) return;
    const f32 w = ms->w * s, h = ms->h * s, y = ms->y + (ms->h - h) * 0.5f;
    f32 x = s == 1.f ? floorf(mx + ms->aux[0] + 0.5f) : mx + ms->aux[0] * s, sx0 = 0.f, sx1 = w;
    if (x < wx0) sx0 = wx0 - x; /* DirectionRect is masked by CompassMask_mc */
    if (x + w > wx1) sx1 = wx1 - x;
    if (sx1 <= sx0) return;
    quad(o, ms->image, x + sx0, y, sx1 - sx0, h, ms->u + sx0 / s, ms->v, (sx1 - sx0) / s, ms->h, alpha_mul(0xFFFFFFFFu, alpha));
}

/* Item info line (SetCrosshairTarget): "WEIGHT <b>w</b>      VALUE <b>v</b>", the numbers in $EverywhereBoldFont 24. */
static void item_info(OskHudList *o, f32 weight, s32 value) {
    const OskHudSprite *a = sprite("text_iteminfo");
    if (!a) return;
    spr_full(o, sprite("item_bar"), 1.f);
    char wv[16], vv[16];
    f32 wr = floorf(weight * 10.f + 0.5f) / 10.f; /* Shared.GlobalFunc.RoundDecimal(aWeight, 1) */
    if (fabsf(wr - floorf(wr)) < 0.05f) snprintf(wv, sizeof wv, "%d", (int)floorf(wr));
    else snprintf(wv, sizeof wv, "%.1f", (double)wr);
    snprintf(vv, sizeof vv, "%d", (int)value);
    TextStyle lab = anchor_style(a, MEDIUM, 0.f);
    TextStyle num = anchor_style(a, BOLD, 24.f * stage_scale());
    num.kern = 0;
    if (!lab.f || !num.f) return;
    const char *runs[5] = {"WEIGHT ", wv, "      VALUE ", vv, NULL};
    const TextStyle *st[4] = {&lab, &num, &lab, &num};
    f32 total = 0.f;
    for (int i = 0; i < 4; i++) total += run_width(st[i], runs[i], (u32)strlen(runs[i]));
    f32 asc = lab.f->ascent > num.f->ascent ? lab.f->ascent : num.f->ascent;
    f32 base = floorf(a->y + 1.5f + asc + 0.5f), pen = floorf(a->x + (a->aux[0] - total) * 0.5f + 0.5f);
    u32 grey = anchor_colour(a, 0, 1.f);
    for (int i = 0; i < 4; i++) {
        run_draw(o, st[i], pen, base, i & 1 ? 0xFFFFFFFFu : grey, runs[i], (u32)strlen(runs[i]));
        pen += run_width(st[i], runs[i], (u32)strlen(runs[i]));
    }
}

void hud_art_build(OskHud *h, const OskHudInput *in, OskHudList *o, const f32 bar_alpha[3]) {
    (void)bar_alpha;
    const f32 fr = in->dt * FPS; /* 24 fps movie frames this tick */
    /* issue #4: element groups grow by the HUD size about the screen point the original locks them to: the compass,
     * enemy bar and quest notes about the compass's top centre, the crosshair group about its centre, the meters
     * about their bottom edges (left / centre / right), the corners' text about their corners */
    const f32 hs = s_hud_scale, ms = fminf(hs, HUD_METER_SCALE_MAX);
    const OskHudSprite *cf = sprite("compass_frame"), *ch = sprite("crosshair");
    const f32 top_x = cf ? cf->x + cf->w * 0.5f : OSK_HUD_W * 0.5f, top_y = cf ? cf->y : 16.f;
    const f32 mid_x = ch ? ch->x + ch->w * 0.5f : OSK_HUD_W * 0.5f, mid_y = ch ? ch->y + ch->h * 0.5f : OSK_HUD_H * 0.5f;
    u32 g0 = o->quad_count;
    /* ---- compass */
    const OskHudSprite *strip = sprite("compass_strip");
    spr_full(o, cf, 1.f);
    if (strip) {
        f32 wx0 = strip->aux[0], wx1 = strip->aux[1], centre = (wx0 + wx1) * 0.5f;
        f32 ppr = A.hdr->compass_px_per_rad, period = 2.f * PI_F * ppr, north = A.hdr->compass_north_x;
        f32 yaw = wrap_pi(in->view_yaw);
        if (yaw < 0.f) yaw += 2.f * PI_F;
        /* strip coordinate under screen x: t(x) = north + yaw*ppr + (x - centre), wrapped into [north, north+period) */
        f32 t0 = north + yaw * ppr + (wx0 - centre);
        while (t0 < north) t0 += period;
        while (t0 >= north + period) t0 -= period;
        f32 x = wx0;
        while (x < wx1 - 0.01f) {
            f32 run = wx1 - x, avail = north + period - t0;
            if (run > avail) run = avail;
            quad(o, strip->image, x, strip->y, run, strip->h, strip->u + t0, strip->v, run, strip->h, 0xFFFFFFFFu);
            x += run;
            t0 = north;
        }
        /* markers (HUDMenu.UpdateCompassMarkers): x = lerp of the heading across the mask window; quest markers
         * outside the window stay pinned to its edge; others are hidden. Location markers draw first (MarkerHolder),
         * quest markers on top (QuestHolder). Foes come between the two: a place's picture is larger than their dot, and those
         * who came out of the camp ahead were not to be seen behind it. */
        for (int pass = 0; pass < 3; pass++)
            for (u32 m = 0; m < in->marker_count && m < OSK_HUD_MAX_MARKERS; m++) {
                const OskHudMarker *mk = &in->markers[m];
                int quest = mk->kind == OSK_HUD_MARK_QUEST || mk->kind == OSK_HUD_MARK_DOOR;
                if ((quest ? 2 : mk->kind == OSK_HUD_MARK_ENEMY) != pass) continue;
                f32 d = wrap_pi(mk->bearing - in->view_yaw);
                f32 mx = centre + d * ppr;
                char nm[24];
                switch (mk->kind) {
                case OSK_HUD_MARK_ENEMY: snprintf(nm, sizeof nm, "marker_enemy"); break;
                case OSK_HUD_MARK_DOOR: snprintf(nm, sizeof nm, "marker_questdoor"); break;
                case OSK_HUD_MARK_PLAYERSET: snprintf(nm, sizeof nm, "marker_playerset"); break;
                case OSK_HUD_MARK_LOCATION: snprintf(nm, sizeof nm, "marker_%s_%u", mk->undiscovered ? "unk" : "loc", mk->type); break;
                default: snprintf(nm, sizeof nm, "marker_quest"); break;
                }
                if (mx < wx0 || mx > wx1) {
                    if (!quest) continue;
                    mx = mx < wx0 ? wx0 : wx1;
                }
                compass_marker(o, sprite(nm), mx, wx0, wx1, mk->alpha ? mk->alpha / 255.f : 1.f, mk->size ? mk->size / 100.f : 1.f);
            }
    }
    /* shout meter (ShoutMeter.SetPercent): < 100 % shows frame lerp(Empty 2, Full 149); the 8 baked steps are
     * cross-faded; >= 100 % = 'Normal' (nothing). FlashShoutMeter plays the 26-frame warning. */
    if (in->has_shout && in->shout < 0.999f) {
        f32 pos = clamp01(in->shout) * 7.f;
        int k = (int)pos;
        f32 t = pos - (f32)k;
        char nm[24];
        snprintf(nm, sizeof nm, "shout_%d", k);
        spr_full(o, sprite(nm), 1.f - t);
        if (k < 7 && t > 0.01f) {
            snprintf(nm, sizeof nm, "shout_%d", k + 1);
            spr_full(o, sprite(nm), t);
        }
    }
    if (in->shout_flash) h->flash_f[2] = 0.f;
    temperature(h, in, o, fr);
    spr_full(o, sprite("shout_warning"), flash_alpha(&h->flash_f[2], kShoutWarning, 26, fr));
    grow(o, g0, top_x, top_y, hs);
    g0 = o->quad_count;
    /* ---- enemy (EnemyHealthMeter: eased; brackets sized to the name: BracketsInstance frame by the name width) */
    if (in->enemy_name) {
        hud_enemy_meter(h, in, fr);
        meter(o, "enemy", h->enemy_pct / 100.f, 1.f);
        const OskHudSprite *ta = sprite("text_enemy");
        f32 frac = 1.f;
        if (ta) {
            TextStyle ts = anchor_style(ta, MEDIUM, 0.f);
            f32 field = ta->aux[0] - 3.f;
            frac = ts.f && field > 0.f ? run_width(&ts, in->enemy_name, (u32)strlen(in->enemy_name)) / field : 1.f;
        }
        char bn[24];
        snprintf(bn, sizeof bn, "enemy_brackets_%d", (int)fminf(8.f, ceilf(frac * 8.f + 0.4f))); /* never narrower than the name, and a little air */
        const OskHudSprite *br = sprite(bn);
        spr_full(o, br ? br : sprite("enemy_brackets"), 1.f);
        if (ta) { /* textAutoSize "shrink": a smaller baked size when the name is wider than the field */
            TextStyle ts = anchor_style(ta, MEDIUM, frac > 1.f ? ta->aux[2] / frac : 0.f);
            u32 col = anchor_colour(ta, 0, 1.f);
            line_box(o, &ts, ta->x, ta->y, ta->aux[0], (int)ta->aux[3], col, in->enemy_name, (u32)strlen(in->enemy_name));
        }
    } else {
        hud_enemy_meter(h, in, fr);
    }
    grow(o, g0, top_x, top_y, hs);
    /* ---- floating quest markers: the tip over the target */
    const OskHudSprite *fm = in->float_count ? sprite("marker_quest") : NULL;
    for (u32 i = 0; fm && i < in->float_count; i++) {
        const OskHudFloat *f = &in->floats[i];
        spr(o, fm, f->x - fm->x - fm->w * 0.5f, f->y - fm->y - fm->h, 0, fm->w, f->alpha);
    }
    g0 = o->quad_count;
    /* ---- crosshair */
    if (in->crosshair && !in->dead) spr_full(o, sprite(in->back || (in->prompt && in->prompt[0] == '~') ? "crosshair_target" : "crosshair"), 1.f);
    grow(o, g0, mid_x, mid_y, hs);
    g0 = o->quad_count; /* the prompt grows down from its top, clear of the subtitles below for as long as it can */
    /* ---- activation prompt "~ Verb Name" or "~ Verb\nName\nmore" (HUDMenu.SetCrosshairTarget): RolloverText holds two centred lines, the
     * verb then the name; RolloverButton_tf (a 100 stage-px box, right-aligned button art) goes to
     * RolloverText._x + getLineMetrics(0).x - 103, i.e. its right edge 5 stage px left of the first line. */
    if (in->prompt && !in->dead) {
        const char *p = in->prompt;
        const OskHudSprite *ra = sprite("text_rollover"), *aa = sprite("text_activate");
        if (p[0] == '~' && ra && aa) {
            p++;
            while (*p == ' ') p++;
            u32 verb_col = in->prompt_steal ? 0xFF3838FFu : 0xFFFFFFFFu;
            if (*p == '!') verb_col = 0xFF3838FFu, p++; /* a crime */
            char verb[64];
            int n = 0;
            const char end = strchr(p, '\n') ? '\n' : ' ';
            while (*p && *p != end && n < (int)sizeof verb - 1) verb[n++] = *p++;
            verb[n] = 0;
            if (!strcmp(verb, "Steal") || !strcmp(verb, "Pickpocket")) verb_col = 0xFF3838FFu;
            while (*p == ' ' || *p == '\n') p++;
            TextStyle ts = anchor_style(ra, MEDIUM, 0.f);
            ts.shadow = 1;
            f32 line_h = ts.f ? ts.f->line_height : ra->aux[2] * 1.2f;
            f32 x1 = line_box(o, &ts, ra->x, ra->y, ra->aux[0], 2, verb_col, verb, (u32)strlen(verb));
            const u32 name_col = (verb_col != 0xFFFFFFFFu) ? verb_col : 0xFFFFFFFFu;
            for (f32 ly = ra->y + line_h; *p; ly += line_h) {
                const u32 len = (u32)strcspn(p, "\n");
                line_box(o, &ts, ra->x, ly, ra->aux[0], 2, name_col, p, len);
                p += len + (p[len] == '\n');
            }
            /* PS-style glyph: the PS3 button art the original ships for the cross (activate) button */
            const OskHudSprite *b = sprite("btn_PS3_A");
            if (b) {
                f32 right = x1 - 1.5f - 5.f * stage_scale(); /* pen started 1.5 px inside the gutter */
                f32 by = aa->y + (aa->aux[1] - b->h) * 0.5f;
                quad(o, b->image, floorf(right - b->w + 0.5f), floorf(by + 0.5f), b->w, b->h, b->u, b->v, b->w, b->h,
                     0xFFFFFFFFu);
            }
            if (in->item_info) item_info(o, in->item_weight, in->item_value);
        }
    }
    if (in->leads_to && !(in->prompt && in->prompt[0] == '~') && !in->dead) { /* SavedRolloverText: the text alone, no button */
        const OskHudSprite *ra = sprite("text_rollover");
        TextStyle ts = {0};
        if (ra) ts = anchor_style(ra, MEDIUM, 0.f), ts.shadow = 1;
        if (ts.f) line_box(o, &ts, ra->x, ra->y, ra->aux[0], 2, 0xFFFFFFFFu, in->leads_to, (u32)strlen(in->leads_to));
    }
    {
        const OskHudSprite *ra = sprite("text_rollover");
        grow(o, g0, mid_x, ra ? ra->y : mid_y, hs);
    }
    if (in->back && !in->dead) {
        const OskHudSprite *ra = sprite("text_rollover"), *b = sprite("btn_PS3_B");
        TextStyle ts = {0};
        if (ra) ts = anchor_style(ra, MEDIUM, 0.f), ts.shadow = 1;
        if (ts.f) {
            const f32 right = OSK_HUD_W * 0.979f, y = OSK_HUD_H * 0.941f - ts.f->line_height * 0.5f, w = run_width(&ts, in->back, (u32)strlen(in->back));
            line_box(o, &ts, right - w - 3.f, y, w + 3.f, 0, 0xFFFFFFFFu, in->back, (u32)strlen(in->back));
            if (b) quad(o, b->image, floorf(right - w - b->w - 6.f), floorf(OSK_HUD_H * 0.941f - b->h * 0.5f), b->w, b->h, b->u, b->v, b->w, b->h, 0xFFFFFFFFu);
        }
    }
    /* ---- meters: health / magicka / stamina / charge (clip fade timeline + Meter.Update easing) */
    {
        f32 v[OSK_HUD_M_COUNT] = {in->av[0], in->av[1], in->av[2], in->charge[0], in->charge[1]};
        if (!h->meter_init) { /* first frame: SetPercent(force), clips stopped on frame 1 (invisible) */
            for (int i = 0; i < OSK_HUD_M_COUNT; i++) h->pct[i] = clamp01(v[i]) * 100.f, h->last_v[i] = v[i];
            h->flash_f[0] = h->flash_f[1] = h->flash_f[2] = -1.f;
            h->meter_init = 1;
        }
        for (int i = 0; i < 3; i++) { /* what is left of a bar that Survival Mode has shortened */
            const f32 lost = in->survival ? clamp01(in->penalty[i]) : 0.f;
            v[i] = clamp01(v[i]) * (1.f - lost);
            h->loss[i] = in->survival ? ease_pct(h->loss[i], lost * 100.f, fr) : 0.f;
        }
        for (int i = 0; i < 3; i++) {
            /* TESV feeds a meter (RunMeterAnim) while it changes; a bar below full keeps changing (regeneration), so
             * it is fed while not full: it stays up, and once full it holds to frame 199 and fades on the reverse */
            int changed = fabsf(v[i] - h->last_v[i]) > 1e-4f;
            if (changed || v[i] < 0.999f || (i == 0 && in->dead)) meter_anim_feed(h, i);
            if (i == 2 && h->last_v[i] < 0.999f && v[i] >= 0.999f) meter_anim_fadeout(h, i); /* FadeOutStamina */
        }
        for (int s = 0; s < 2; s++) { /* SetChargeMeterPercent(pct, force, left, show) / FadeOutChargeMeters */
            int i = OSK_HUD_M_CHARGE_L + s;
            int was = h->anim_dir[i] > 0 || h->anim_f[i] > 0.f;
            if (in->charge_shown[s] && (!was || fabsf(v[i] - h->last_v[i]) > 1e-4f)) meter_anim_feed(h, i);
            if (!in->charge_shown[s] && h->anim_dir[i] > 0) meter_anim_fadeout(h, i);
        }
        if (in->flash_magicka) h->flash_f[0] = 0.f, meter_anim_feed(h, 1); /* StartBlinking also runs the bar */
        if (in->flash_stamina) h->flash_f[1] = 0.f, meter_anim_feed(h, 2);
        f32 al[OSK_HUD_M_COUNT];
        for (int i = 0; i < OSK_HUD_M_COUNT; i++) {
            al[i] = meter_anim_step(h, i, fr);
            h->pct[i] = ease_pct(h->pct[i], clamp01(v[i]) * 100.f, fr);
            h->last_v[i] = v[i];
        }
        const OskHudSprite *me = sprite("magicka_empty"), *he = sprite("health_empty"), *se = sprite("stamina_empty");
        g0 = o->quad_count;
        meter(o, "magicka", h->pct[1] / 100.f, al[1]);
        meter_loss(o, "magicka", "penalty_magicka", h->loss[1] / 100.f, al[1]);
        meter(o, "charge_l", h->pct[3] / 100.f, al[3]);
        spr_full(o, sprite("flash_magicka"), flash_alpha(&h->flash_f[0], kFlashMagicka, 30, fr));
        if (me) grow(o, g0, me->x, me->y + me->h, ms);
        g0 = o->quad_count;
        meter(o, "health", h->pct[0] / 100.f, al[0]);
        meter_loss(o, "health", "penalty_health", h->loss[0] / 100.f, al[0]);
        if (he) grow(o, g0, he->x + he->w * 0.5f, he->y + he->h, ms);
        g0 = o->quad_count;
        meter(o, "stamina", h->pct[2] / 100.f, al[2]);
        meter_loss(o, "stamina", "penalty_stamina", h->loss[2] / 100.f, al[2]);
        meter(o, "charge_r", h->pct[4] / 100.f, al[4]);
        spr_full(o, sprite("flash_stamina"), flash_alpha(&h->flash_f[1], kFlashStamina, 30, fr));
        if (se) grow(o, g0, se->x + se->w, se->y + se->h, ms);
    }
    /* ---- arrow count (ShowArrowCount; ArrowInfoInstance: 0..14 fade in, PlayReverse at 299; hide = reverse from 15) */
    g0 = o->quad_count;
    {
        const char *an = in->ammo_shown && in->ammo_name ? in->ammo_name : NULL;
        if (an && (!h->arrow_shown || strncmp(an, h->arrow_last, sizeof h->arrow_last - 1) || in->ammo_count != h->arrow_last_count)) {
            h->arrow_dir = 1; /* ShowArrowCount(count, false, name): PlayForward */
            snprintf(h->arrow_last, sizeof h->arrow_last, "%s", an);
            h->arrow_last_count = in->ammo_count;
        } else if (!an && h->arrow_shown) { /* ShowArrowCount(.., true): from frame 15 in reverse */
            if (h->arrow_f > 15.f) h->arrow_f = 15.f;
            h->arrow_dir = -1;
        }
        h->arrow_shown = an != NULL;
        if (h->arrow_dir > 0) {
            h->arrow_f += fr;
            if (h->arrow_f >= 299.f) h->arrow_f = 299.f, h->arrow_dir = -1;
        } else if (h->arrow_dir < 0) {
            h->arrow_f -= fr;
            if (h->arrow_f <= 0.f) h->arrow_f = 0.f, h->arrow_dir = 0;
        }
        f32 a = clamp01(h->arrow_f / 14.f);
        if (a > 0.f && h->arrow_last[0]) {
            char t[72];
            snprintf(t, sizeof t, "%s (%d)", h->arrow_last, (int)h->arrow_last_count);
            spr_full(o, sprite("arrow_icon"), a);
            text_anchor(o, "text_arrows", MEDIUM, 0, a, t);
        }
        const OskHudSprite *ai = sprite("arrow_icon");
        if (ai) grow(o, g0, ai->x + ai->w, ai->y + ai->h, hs);
    }
    /* ---- sneak eye above the crosshair: SneakAnimInstance 'invisible' .. 'visible' by detection; the meter fades in
     * / out over 5 frames; the label (SneakTextHolder) fades in over 4 frames on every change, holds to frame 40 and
     * fades out by frame 44 */
    g0 = o->quad_count;
    {
        f32 target = in->sneaking && !in->dead ? 1.f : 0.f, rate = fr / 4.f;
        h->sneak_a = h->sneak_a < target ? fminf(target, h->sneak_a + rate) : fmaxf(target, h->sneak_a - rate);
        const char *lab = in->sneaking && in->sneak_label ? in->sneak_label : "";
        if (strncmp(lab, h->sneak_last, sizeof h->sneak_last - 1)) {
            snprintf(h->sneak_last, sizeof h->sneak_last, "%s", lab);
            h->sneak_text_f = 0.f;
        } else {
            h->sneak_text_f += fr;
        }
        if (h->sneak_a > 0.f) {
            f32 dl = clamp01(in->detection);
            char n[16];
            snprintf(n, sizeof n, "sneak_%d", (int)(dl * 8.f + 0.5f));
            spr_full(o, sprite(n), h->sneak_a);
            f32 tf = h->sneak_text_f, ta = tf < 4.f ? tf / 4.f : tf < 39.f ? 1.f : (44.f - tf) / 5.f;
            if (h->sneak_last[0] && ta > 0.f) text_anchor(o, "text_sneak", MEDIUM, 0, h->sneak_a * clamp01(ta), h->sneak_last);
        }
    }
    grow(o, g0, mid_x, mid_y, hs);
    /* ---- quest updates / skill increases (centre top) */
    g0 = o->quad_count;
    quest_notes(h, in->dt, o);
    grow(o, g0, top_x, top_y, hs);
    /* ---- top-left messages */
    messages_at(h, in->dt, o);
    /* ---- location banner (SetLocationName -> LocationNameBase.gotoAndPlay(1): 170 frames, 0..9 fade in, 161..169 out) */
    const char *loc = in->location ? in->location : "";
    if (strncmp(loc, h->last_location, sizeof h->last_location - 1)) {
        snprintf(h->last_location, sizeof h->last_location, "%s", loc);
        h->loc_t = *loc ? 0.f : 1e9f;
    } else {
        h->loc_t += in->dt;
    }
    f32 lf = h->loc_t * FPS;
    if (*loc && lf < 169.f) {
        f32 a = lf < 9.f ? lf / 9.f : lf <= 160.f ? 1.f : (169.f - lf) / 9.f;
        char up[OSK_HUD_TEXT_LEN];
        osk_utf8_upper(up, sizeof up, loc);
        const OskHudSprite *la = sprite("text_location");
        g0 = o->quad_count;
        text_anchor(o, "text_location", MEDIUM, 0, a, up);
        if (la) grow(o, g0, la->x + la->aux[0], la->y, hs);
    }
    /* ---- help message (ShowAsHelpMessage): the help slot, left of centre at mid height, as the game draws it */
    if (in->help && in->help[0] && in->help_alpha > 0.f) {
        const u32 a = (u32)(clamp01(in->help_alpha) * 255.f + 0.5f);
        text_box(o, MEDIUM, 22.f, OSK_HUD_W * 0.08f, OSK_HUD_H * 0.46f, OSK_HUD_W * 0.42f, 0, (a << 24) | 0x00FFFFFFu, in->help);
    }
    /* ---- subtitles */
    if (in->subtitle) osk_hud_subtitle(o, NULL, in->subtitle);
    if (in->dead) text_box(o, MEDIUM, 24.f, 0.f, OSK_HUD_H / 2 - 20, OSK_HUD_W, 2, 0xFFFFFFFFu, "You Died");
}
