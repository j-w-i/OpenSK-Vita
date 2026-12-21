/* engine/hud: OSKU art view (see hud_view.h). */
#include "hud/hud_view.h"

#include <osk/utf8.h>

#include <math.h>
#include <string.h>

int osk_hud_view_init(OskHudView *v, const void *file, u32 size, u32 image_base) {
    memset(v, 0, sizeof *v);
    const OskHudFile *h = (const OskHudFile *)file;
    if (!file || size < sizeof *h || h->magic != OSK_HUD_FILE_MAGIC || h->version != OSK_HUD_FILE_VERSION) return -1;
    if ((u64)h->images_off + (u64)h->image_count * sizeof(OskHudImage) > size ||
        (u64)h->sprites_off + (u64)h->sprite_count * sizeof(OskHudSprite) > size ||
        (u64)h->fonts_off + (u64)h->font_count * sizeof(OskHudFont) > size ||
        (u64)h->glyphs_off + (u64)h->glyph_count * sizeof(OskHudGlyph) > size)
        return -1;
    if ((u64)h->kern_off + (u64)h->kern_count * sizeof(OskHudKern) > size) return -1;
    const u8 *b = (const u8 *)file;
    const OskHudImage *im = (const OskHudImage *)(b + h->images_off);
    for (u32 i = 0; i < h->image_count; i++) {
        u64 need = (u64)im[i].width * im[i].height * (im[i].format == OSK_HUD_IMG_A8 ? 1u : 4u);
        if (im[i].data_size < need || (u64)im[i].data_off + im[i].data_size > size) return -1;
    }
    const OskHudFont *f = (const OskHudFont *)(b + h->fonts_off);
    for (u32 i = 0; i < h->font_count; i++)
        if ((u64)f[i].first_glyph + f[i].glyph_count > h->glyph_count || f[i].image >= h->image_count) return -1;
    const OskHudSprite *sp = (const OskHudSprite *)(b + h->sprites_off);
    for (u32 i = 0; i < h->sprite_count; i++)
        if (sp[i].image >= h->image_count) return -1;
    v->base = b;
    v->size = size;
    v->image_base = image_base;
    v->hdr = h;
    v->images = im;
    v->sprites = sp;
    v->fonts = f;
    v->glyphs = (const OskHudGlyph *)(b + h->glyphs_off);
    return 0;
}

const OskHudSprite *osk_hud_view_sprite(const OskHudView *v, const char *name) {
    if (!v->hdr || !name) return NULL;
    u32 lo = 0, hi = v->hdr->sprite_count;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        int c = strncmp(v->sprites[mid].name, name, OSK_HUD_NAME_LEN);
        if (c == 0) return &v->sprites[mid];
        if (c < 0) lo = mid + 1;
        else hi = mid;
    }
    return NULL;
}

static void quad(const OskHudView *v, OskHudList *o, u32 image, f32 x, f32 y, f32 w, f32 h, f32 u, f32 vv, f32 uw, f32 vh,
                 u32 rgba) {
    if (o->quad_count >= OSK_HUD_MAX_QUADS || w <= 0.f || h <= 0.f || !(rgba >> 24)) return;
    const OskHudImage *im = &v->images[image];
    OskHudQuad *q = &o->quads[o->quad_count++];
    q->x = x, q->y = y, q->w = w, q->h = h;
    q->u0 = u / im->width, q->v0 = vv / im->height;
    q->u1 = (u + uw) / im->width, q->v1 = (vv + vh) / im->height;
    q->rgba = rgba, q->image = v->image_base + image;
}

void osk_hud_view_sprite_at(const OskHudView *v, OskHudList *o, const OskHudSprite *s, f32 dx, f32 dy, u32 rgba) {
    if (!v->hdr || !s || !s->w) return;
    quad(v, o, s->image, s->x + dx, s->y + dy, s->w, s->h, s->u, s->v, s->w, s->h, rgba);
}

void osk_hud_view_sprite_span(const OskHudView *v, OskHudList *o, const OskHudSprite *s, f32 dx, f32 dy, f32 x0, f32 x1,
                              u32 rgba) {
    if (!v->hdr || !s || !s->w) return;
    if (x0 < 0.f) x0 = 0.f;
    if (x1 > (f32)s->w) x1 = (f32)s->w;
    if (x1 <= x0) return;
    quad(v, o, s->image, s->x + dx + x0, s->y + dy, x1 - x0, s->h, s->u + x0, s->v, x1 - x0, s->h, rgba);
}

static const OskHudFont *font(const OskHudView *v, f32 px, const char *name) {
    const OskHudFont *best = NULL;
    f32 bd = 1e9f;
    for (u32 i = 0; v->hdr && i < v->hdr->font_count; i++) {
        if (name && strncmp(v->fonts[i].name, name, OSK_HUD_NAME_LEN)) continue;
        f32 d = fabsf((f32)v->fonts[i].size_px - px);
        if (d < bd) bd = d, best = &v->fonts[i];
    }
    return best;
}

static const OskHudGlyph *glyph(const OskHudView *v, const OskHudFont *f, u32 code) {
    const OskHudGlyph *g = v->glyphs + f->first_glyph;
    u32 lo = 0, hi = f->glyph_count;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if (g[mid].code == code) return &g[mid];
        if (g[mid].code < code) lo = mid + 1;
        else hi = mid;
    }
    return NULL;
}

/* The glyph of `code` for text in `f`, `*k` its scale (kanji are baked at one size only: hud_art.c glyph_for). */
static const OskHudGlyph *glyph_for(const OskHudView *v, const OskHudFont *f, u32 code, f32 *k) {
    const OskHudGlyph *g = glyph(v, f, code);
    *k = 1.f;
    if (g || !osk_utf8_wide(code)) return g;
    for (u32 i = 0; !g && i < v->hdr->font_count; i++)
        if ((g = glyph(v, &v->fonts[i], code)) && v->fonts[i].size_px) *k = (f32)f->size_px / (f32)v->fonts[i].size_px;
    return g;
}

static f32 kern(const OskHudView *v, const OskHudFont *f, u32 left, u32 right) {
    const OskHudKern *k = (const OskHudKern *)(v->base + v->hdr->kern_off);
    u32 fi = (u32)(f - v->fonts), lo = 0, hi = v->hdr->kern_count;
    while (lo < hi) {
        u32 m = (lo + hi) / 2;
        if (k[m].font < fi || (k[m].font == fi && (k[m].left < left ||
            (k[m].left == left && k[m].right < right)))) lo = m + 1;
        else hi = m;
    }
    return lo < v->hdr->kern_count && k[lo].font == fi && k[lo].left == left && k[lo].right == right
        ? k[lo].adjust_q4 / 16.f : 0.f;
}

static f32 width_n(const OskHudView *v, const OskHudFont *f, const char *s, u32 n, f32 spacing, int kerning) {
    f32 w = 0.f, k;
    u32 prev = 0, c;
    for (const char *e = s + strnlen(s, n); (c = osk_utf8_next(&s, e)); prev = c) {
        const OskHudGlyph *g = glyph_for(v, f, c, &k);
        if (g) {
            if (prev && kerning) w += kern(v, f, prev, c);
            w += g->advance_q4 / 16.f * k + spacing;
        }
    }
    return w;
}

int osk_hud_view_has(const OskHudView *v, u32 code) {
    f32 k;
    return v->hdr && v->hdr->font_count && glyph_for(v, v->fonts, code, &k) != NULL;
}

f32 osk_hud_view_text_width(const OskHudView *v, f32 px, const char *s) {
    const OskHudFont *f = font(v, px, NULL);
    return f && s ? width_n(v, f, s, 0xFFFFFFFFu, 0, 0) : 0.f;
}

static void line(const OskHudView *v, OskHudList *o, const OskHudFont *f, f32 x, f32 y, f32 w, int align, u32 rgba,
                 const char *s, u32 n, f32 spacing, int kerning) {
    f32 tw = width_n(v, f, s, n, spacing, kerning);
    f32 pen = x + 1.5f;
    if (align == 1) pen = x + w - 1.5f - tw;
    if (align == 2) pen = x + (w - tw) * 0.5f;
    pen = floorf(pen + 0.5f);
    f32 base = floorf(y + 1.5f + f->ascent + 0.5f);
    u32 prev = 0, c;
    f32 k;
    for (const char *e = s + strnlen(s, n); (c = osk_utf8_next(&s, e)); prev = c) {
        const OskHudGlyph *g = glyph_for(v, f, c, &k);
        if (!g) continue;
        if (prev && kerning) pen += kern(v, f, prev, c);
        /* whole-pixel glyph origin: with fractional advances a bilinear sample crossed the glyph's atlas cell and drew
         * slivers of the neighbouring glyph (HARDWARE skills_screen: "TWO-HANDED", "ALTERATION") */
        if (g->w) quad(v, o, f->image, floorf(pen + g->x_off * k + 0.5f), base + g->y_off * k, g->w * k, g->h * k, g->u, g->v, g->w, g->h, rgba);
        pen += g->advance_q4 / 16.f * k + spacing;
    }
}

void osk_hud_view_text(const OskHudView *v, OskHudList *o, f32 px, f32 x, f32 y, f32 w, int align, u32 rgba, const char *s) {
    osk_hud_view_text_font(v, o, NULL, px, x, y, w, align, rgba, s);
}

void osk_hud_view_text_font(const OskHudView *v, OskHudList *o, const char *family,
                          f32 px, f32 x, f32 y, f32 w, int align, u32 rgba, const char *s) {
    const OskHudFont *f = font(v, px, family);
    if (f && s && *s) line(v, o, f, x, y, w, align, rgba, s, (u32)strlen(s), 0, 0);
}

static u32 mul_alpha(u32 rgba, f32 a) {
    if (a < 0.f) a = 0.f;
    if (a > 1.f) a = 1.f;
    return (rgba & 0x00FFFFFFu) | ((u32)((f32)(rgba >> 24) * a + 0.5f) << 24);
}

int osk_hud_view_anchor_font(const OskHudView *v, OskHudList *o, const char *anchor, const char *name, u32 rgba, f32 alpha, int wrap,
                        const char *s) {
    const OskHudSprite *a = osk_hud_view_sprite(v, anchor);
    if (!a || !s || !*s) return 0;
    const OskHudFont *f = font(v, a->aux[2], name);
    if (!f) return 0;
    u32 col;
    memcpy(&col, &a->fill_x0, 4);
    if (rgba) col = (rgba & 0x00FFFFFFu) | (col & 0xFF000000u);
    col = mul_alpha(col, alpha);
    f32 spacing = a->fill_x1;
    int kerning = (a->flags & OSK_HUD_SPRITE_KERN) != 0;
    if (!wrap) {
        line(v, o, f, a->x, a->y, a->aux[0], (int)a->aux[3], col, s, (u32)strlen(s), spacing, kerning);
        return 1;
    }
    int lines = 0;
    f32 y = a->y, maxw = a->aux[0] - 3.f;
    while (*s) {
        u32 n = 0, cut = 0;
        while (s[n] && s[n] != '\n') {
            const char *next = s + n;
            const u32 c = osk_utf8_next(&next, s + n + 4), end = c ? (u32)(next - s) : (u32)strlen(s);
            if (c == ' ' || (n && osk_utf8_breaks_before(c))) cut = n;
            if (width_n(v, f, s, end, spacing, kerning) > maxw && n) break;
            n = end;
        }
        if (s[n] && s[n] != '\n' && cut) n = cut;
        line(v, o, f, a->x, y, a->aux[0], (int)a->aux[3], col, s, n, spacing, kerning);
        lines++;
        s += n;
        while (*s == ' ' || *s == '\n') s++;
        y += f->line_height;
    }
    return lines;
}

int osk_hud_view_anchor(const OskHudView *v, OskHudList *o, const char *anchor, u32 rgba, f32 alpha, int wrap,
                        const char *s) {
    return osk_hud_view_anchor_font(v, o, anchor, NULL, rgba, alpha, wrap, s);
}

void osk_hud_rect(OskHudList *o, f32 x, f32 y, f32 w, f32 h, u32 rgba) {
    if (o->rect_count >= OSK_HUD_MAX_RECTS) return;
    OskHudRect *r = &o->rects[o->rect_count++];
    r->x = (s16)lrintf(x), r->y = (s16)lrintf(y), r->w = (s16)lrintf(w), r->h = (s16)lrintf(h);
    r->rgba = rgba;
}
