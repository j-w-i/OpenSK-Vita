/* Text fields: plain and HTML text, formats, wrapping, the shrink / auto-size rules, glyph drawing. */
#include "swf_int.h"

#include <osk/utf8.h>

static float wf(u32 w) {
    float f;
    memcpy(&f, &w, 4);
    return f;
}
/* font record {name, nsizes, sizes}; size {px, ascent, descent, leading, nglyph, glyphs}; glyph 11 words */
static const u32 *font_rec(P *p, u32 f) { return (const u32 *)PAK(p, p->h[12]) + (f < p->h[11] ? f : 0) * 3; }
static const u32 *font_size(P *p, u32 f, u32 i) { return (const u32 *)PAK(p, font_rec(p, f)[2]) + i * 6; }
static const u32 *big(P *p, u32 f) { return font_size(p, f, font_rec(p, f)[1] - 1); }
static const u32 *glyph(P *p, const u32 *sz, u32 code) {
    const u32 *g = PAK(p, sz[5]);
    u32 lo = 0, hi = sz[4];
    while (lo < hi) {
        u32 m = (lo + hi) / 2;
        if (g[m * 11] < code) lo = m + 1;
        else hi = m;
    }
    return lo < sz[4] && g[lo * 11] == code ? g + lo * 11 : NULL;
}
static int font_index(P *p, const char *name, int dflt) {
    for (u32 i = 0; i < p->h[11]; i++)
        if (!strcasecmp((const char *)PAK(p, font_rec(p, i)[0]), name)) return (int)i;
    return dflt;
}
/* The glyph of `code` in font `f` for size `sz`; `*sz` becomes the size it was baked at (kanji exist at one size only). */
static const u32 *glyph_any(P *p, u32 f, const u32 **sz, u32 code) {
    const u32 *g = glyph(p, *sz, code);
    if (g || !osk_utf8_wide(code)) return g;
    for (u32 i = 0; !g && i < font_rec(p, f)[1]; i++)
        if ((g = glyph(p, font_size(p, f, i), code))) *sz = font_size(p, f, i);
    return g;
}
const char *swfi_translate(P *p, const char *s) {
    if (s[0] != '$') return s;
    const u32 *t = PAK(p, p->h[16]);
    u32 lo = 0, hi = p->h[15];
    while (lo < hi) {
        u32 m = (lo + hi) / 2;
        int c = strcmp((const char *)PAK(p, t[m * 2]), s);
        if (!c) return (const char *)PAK(p, t[m * 2 + 1]);
        if (c < 0) lo = m + 1;
        else hi = m;
    }
    return s;
}

/* ---- content ------------------------------------------------------------------------------------------------------ */
static void reset(Text *t) {
    free(t->s);
    free(t->run);
    free(t->html_src);
    t->s = NULL;
    t->html_src = NULL;
    t->run = NULL;
    t->len = t->nrun = 0;
    t->dirty = 1;
}
static void add_run(Text *t, const char *s, u32 n, const Fmt *f) {
    char *ns = realloc(t->s, t->len + n + 1);
    if (!ns) return;
    t->s = ns;
    memcpy(t->s + t->len, s, n);
    t->s[t->len + n] = 0;
    if (t->nrun && !memcmp(&t->run[t->nrun - 1].f, f, sizeof *f)) {
        t->run[t->nrun - 1].len += n;
        t->len += n;
        return;
    }
    Run *nr = realloc(t->run, (t->nrun + 1) * sizeof *nr);
    if (!nr) return;
    t->run = nr;
    Run *r = &t->run[t->nrun++];
    memset(r, 0, sizeof *r);
    r->at = t->len;
    r->len = n;
    r->f = *f;
    t->len += n;
}
static int attr(const char *tag, const char *end, const char *name, char *out, size_t cap) {
    size_t nl = strlen(name);
    for (const char *c = tag; c + nl + 1 < end; c++) {
        if (strncasecmp(c, name, nl) || c[nl] != '=' || (c > tag && c[-1] != ' ')) continue;
        c += nl + 1;
        char q = *c == '"' || *c == '\'' ? *c++ : 0;
        size_t n = 0;
        while (c < end && (q ? *c != q : *c != ' ' && *c != '/') && n + 1 < cap) out[n++] = *c++;
        out[n] = 0;
        return 1;
    }
    return 0;
}
static u32 rgb_swap(u32 c) { return (c >> 16 & 0xFF) | (c & 0xFF00) | (c & 0xFF) << 16; }
static void parse_html(P *p, Text *t, const char *s) {
    Fmt st[24], f = t->def;
    int sp = 0;
    char b[2048], v[96];
    size_t n = 0;
    int pending_break = 0;
#define FLUSH() do { if (n) { b[n] = 0; const char *tr = swfi_translate(p, b); add_run(t, tr, (u32)strlen(tr), &f); n = 0; } } while (0)
    while (*s) {
        if (*s == '<') {
            const char *e = strchr(s, '>');
            if (!e) break;
            const char *g = s + 1;
            FLUSH();
            if (*g == '/') {
                if (!strncasecmp(g + 1, "p", 1) || !strncasecmp(g + 1, "li", 2)) pending_break = 1;
                if (sp > 0 && strncasecmp(g + 1, "br", 2)) f = st[--sp];
            } else if (!strncasecmp(g, "br", 2) || !strncasecmp(g, "sbr", 3)) {
                add_run(t, "\n", 1, &f);
            } else if (e[-1] != '/') {
                if (sp < 24) st[sp++] = f;
                if (pending_break && (g[0] == 'p' || g[0] == 'P')) {
                    add_run(t, "\n", 1, &f);
                    pending_break = 0;
                }
                if (attr(g, e, "align", v, sizeof v)) f.align = !strcasecmp(v, "center") ? 2 : !strcasecmp(v, "right") ? 1 : !strcasecmp(v, "justify") ? 3 : 0;
                if (attr(g, e, "face", v, sizeof v)) f.font = (u16)font_index(p, v, f.font);
                if (attr(g, e, "size", v, sizeof v)) f.size = (float)(v[0] == '+' || v[0] == '-' ? f.size + atof(v) : atof(v));
                if (attr(g, e, "color", v, sizeof v)) f.rgb = rgb_swap((u32)strtoul(v[0] == '#' ? v + 1 : v, NULL, 16));
                if (attr(g, e, "letterspacing", v, sizeof v)) f.spacing = (float)atof(v);
                if (attr(g, e, "leading", v, sizeof v)) f.leading = (float)atof(v);
                if ((g[0] == 'u' || g[0] == 'U') && g[1] == '>') f.under = 1;
            }
            s = e + 1;
            continue;
        }
        if (pending_break) {
            add_run(t, "\n", 1, &f);
            pending_break = 0;
        }
        if (n + 8 > sizeof b) {
            b[n] = 0;
            add_run(t, b, (u32)n, &f);
            n = 0;
        }
        if (*s == '&') {
            static const struct { const char *e, *r; } ent[] = {{"&amp;", "&"}, {"&lt;", "<"}, {"&gt;", ">"}, {"&quot;", "\""}, {"&apos;", "'"}, {"&nbsp;", " "}};
            size_t k = 0;
            for (; k < 6; k++)
                if (!strncmp(s, ent[k].e, strlen(ent[k].e))) break;
            if (k < 6) {
                b[n++] = ent[k].r[0];
                s += strlen(ent[k].e);
                continue;
            }
            if (s[1] == '#') {
                char *e;
                long c = strtol(s + 2, &e, 10);
                if (*e == ';' && c > 0 && c < 128) {
                    b[n++] = (char)c;
                    s = e + 1;
                    continue;
                }
            }
        }
        if (*s == '\r') {
            s++;
            continue;
        }
        b[n++] = *s++;
    }
    FLUSH();
#undef FLUSH
}
void swfi_text_set(P *p, Clip *c, const char *s, int html) {
    Text *t = c->tx;
    if (html) {
        s = swfi_translate(p, s);
        if (t->html_src && !strcmp(t->html_src, s)) return;
        char *keep = strdup(s);
        reset(t);
        if (!*s) t->def.spacing = 0; /* emptied: what follows starts afresh */
        parse_html(p, t, s);
        t->html_src = keep;
    } else {
        s = swfi_translate(p, s);
        if (t->s && !t->html_src && t->nrun <= 1 && !strcmp(t->s, s) && (!t->nrun || !memcmp(&t->run[0].f, &t->def, sizeof t->def))) return;
        char *copy = strdup(s);
        reset(t);
        if (copy) add_run(t, copy, (u32)strlen(copy), &t->def);
        free(copy);
    }
    if (!t->s) add_run(t, "", 0, &t->def);
}

Text *swfi_text_new(P *p, u32 ch) {
    Text *t = calloc(1, sizeof *t);
    if (!t) abort();
    t->select = 1;
    t->alpha = 255;
    t->def.size = 12;
    t->x1 = 100;
    t->y1 = 20;
    t->scroll_line = 1;
    if (ch) {
        const u32 *r = PAK(p, char_rec(p, ch)[1]);
        t->x0 = wf(r[0]), t->y0 = wf(r[1]), t->x1 = wf(r[2]), t->y1 = wf(r[3]);
        t->def.font = (u16)r[4];
        t->def.size = wf(r[5]);
        t->def.rgb = r[6] & 0xFFFFFF;
        t->alpha = (u8)(r[6] >> 24);
        t->def.align = (u8)r[7];
        t->def.lm = wf(r[8]), t->def.rm = wf(r[9]), t->def.indent = wf(r[10]), t->def.leading = wf(r[11]);
        t->html = r[12] & 1, t->multiline = r[12] >> 1 & 1, t->wrap = r[12] >> 2 & 1;
        t->def.spacing = wf(r[15]);
        const char *s = r[14] ? (const char *)PAK(p, r[14]) : "";
        if (t->html) {
            parse_html(p, t, s);
            if (t->nrun) t->def = t->run[0].f;
            t->def.spacing = floorf(t->def.spacing); /* new text gets whole px */
        } else {
            s = swfi_translate(p, s);
            add_run(t, s, (u32)strlen(s), &t->def);
        }
    }
    if (!t->s) add_run(t, "", 0, &t->def);
    t->dirty = 1;
    return t;
}
void swfi_text_free(Text *t) {
    reset(t);
    free(t->g);
    free(t->ln);
    free(t);
}

/* ---- layout ------------------------------------------------------------------------------------------------------- */
static void put_glyph(Text *t, GlyphPos g) {
    if (t->ng == t->cg) {
        u32 nc = t->cg ? t->cg * 2 : 32;
        GlyphPos *ng = realloc(t->g, nc * sizeof *ng);
        if (!ng) return;
        t->g = ng;
        t->cg = nc;
    }
    t->g[t->ng++] = g;
}
static Line *put_line(Text *t) {
    if (t->nln == t->cln) {
        u32 nc = t->cln ? t->cln * 2 : 4;
        Line *nl = realloc(t->ln, nc * sizeof *nl);
        if (!nl) return NULL;
        t->ln = nl;
        t->cln = nc;
    }
    Line *l = &t->ln[t->nln++];
    memset(l, 0, sizeof *l);
    return l;
}
static const Run *run_at(const Text *t, u32 at) {
    for (u32 i = 0; i < t->nrun; i++)
        if (at < t->run[i].at + t->run[i].len) return &t->run[i];
    return t->nrun ? &t->run[t->nrun - 1] : NULL;
}
static void layout(P *p, Text *t, float k) {
    t->ng = t->nln = 0;
    t->tw = t->th = 0;
    int wrap = t->wrap && t->multiline && !(t->autosize && !t->wrap);
    const Fmt *f0 = t->nrun ? &t->run[0].f : &t->def;
    float avail = t->x1 - t->x0 - 4.f - f0->lm - f0->rm, y = 0;
    const char *s = t->s, *end = t->s + t->len;
    for (;;) {
        Line *l = put_line(t);
        if (!l) return;
        u32 g0 = t->ng;
        l->at = (u32)(s - t->s);
        float x = s == t->s ? f0->indent : 0, brk_x = 0;
        const char *brk = NULL;
        u32 brk_g = 0;
        int more = 0;
        const Run *r = run_at(t, l->at);
        const Fmt *f = r ? &r->f : &t->def;
        const u32 *sz = big(p, f->font);
        l->asc = wf(sz[1]) * f->size * k / wf(sz[0]);
        l->desc = wf(sz[2]) * f->size * k / wf(sz[0]);
        l->lead = f->leading; /* Skyrim's player leaves the font's own leading out */
        u8 align = f->align;
        while (s < end) {
            const char *at = s;
            r = run_at(t, (u32)(s - t->s));
            f = &r->f;
            u32 c = osk_utf8_next(&s, end);
            if (!c) break;
            if (c == '\n' || c == '\r') {
                if (t->multiline || s < end) more = 1;
                break;
            }
            sz = big(p, f->font);
            float fs = f->size * k, ks = fs / wf(sz[0]);
            float a = wf(sz[1]) * ks, d = wf(sz[2]) * ks;
            if (a > l->asc) l->asc = a;
            if (d > l->desc) l->desc = d;
            const u32 *gs = sz, *g = glyph_any(p, f->font, &gs, c);
            if (!g) g = glyph(p, sz, c == 0xA0 ? ' ' : '?');
            float adv = (g ? wf(g[1]) : 0) * (gs == sz ? ks : fs / wf(gs[0])) + f->spacing;
            if (wrap && x + adv > avail + 0.05f && c != ' ' && t->ng > g0) {
                if (brk) {
                    s = brk;
                    t->ng = brk_g;
                    x = brk_x;
                } else
                    s = at;
                more = 1;
                break;
            }
            if (c != ' ' && t->ng > g0 && osk_utf8_breaks_before(c)) {
                brk = at;
                brk_g = t->ng;
                brk_x = x;
            }
            if (c == ' ') {
                brk = s;
                brk_g = t->ng;
                brk_x = x;
            }
            GlyphPos gp = {f->font, 0, x, 0, fs, f->rgb};
            gp.gi = (u16)c;
            if (c != ' ') put_glyph(t, gp);
            x += adv;
        }
        l = &t->ln[t->nln - 1];
        l->len = (u32)(s - t->s) - l->at;
        l->w = x;
        float ox = align == 1 ? avail - x : align == 2 ? (avail - x) * 0.5f : 0;
        if (t->autosize && !wrap && align) ox = 0; /* the box follows the text */
        l->x = 2.f + f0->lm + ox;
        l->y = y;
        for (u32 i = g0; i < t->ng; i++) t->g[i].x += l->x, t->g[i].y = y + l->asc;
        if (x > t->tw) t->tw = x;
        y += l->asc + l->desc + l->lead;
        t->th = y - l->lead;
        if (!more) break;
    }
}
void swfi_text_layout(P *p, Text *t) {
    t->dirty = 0;
    layout(p, t, 1.f);
    if (t->shrink && t->len) {
        float w = t->x1 - t->x0 - 3.f, h = t->y1 - t->y0 - 1.f, k = 1.f;
        for (int i = 0; i < 30 && (t->tw > w || (t->multiline && t->th > h)); i++) {
            k *= !t->multiline && t->tw > w && i == 0 ? (w / t->tw > 0.3f ? w / t->tw : 0.3f) : 0.95f;
            if (k < 0.25f) break;
            layout(p, t, k);
        }
    }
    if (t->autosize) {
        int wrap = t->wrap && t->multiline;
        if (!wrap) {
            float w = t->tw + 4.f;
            if (t->autosize == 1) t->x1 = t->x0 + w;
            else if (t->autosize == 3) t->x0 = t->x1 - w;
            else {
                float m = (t->x0 + t->x1) * 0.5f;
                t->x0 = m - w * 0.5f;
                t->x1 = m + w * 0.5f;
            }
        }
        t->y1 = t->y0 + t->th + 4.f;
    } else if (t->vauto)
        t->y1 = t->y0 + t->th + 4.f;
}

void swfi_text_draw(P *p, Text *t, const float *m, const float *mul, const float *add, SwfEmit emit, void *user, const float *clip,
                    const u32 *shadow) {
    if (t->dirty) swfi_text_layout(p, t);
    if (!t->ng) return;
    float a = mul[3] * (float)t->alpha / 255.f + add[3];
    if (a <= 0.004f) return;
    if (a > 1) a = 1;
    float sx = hypotf(m[0], m[1]), sy = hypotf(m[2], m[3]), oy = t->y0 + 2.f;
    float h = t->y1 - t->y0;
    if (t->valign == 1) oy = t->y0 + (h - t->th) * 0.5f;
    else if (t->valign == 2) oy = t->y1 - t->th - 2.f;
    int first = t->scroll_line > 1 ? t->scroll_line - 1 : 0;
    if (first && (u32)first < t->nln) oy -= t->ln[first].y;
    int upright = fabsf(m[1]) < 1e-4f && fabsf(m[2]) < 1e-4f;
    const u32 page = p->h[18];
    /* A drop shadow is the glyphs drawn first in its colour, twice, a little apart, for its soft edge. */
    const int passes = shadow ? 3 : 1;
    for (u32 n = 0; n < t->ng * (u32)passes; n++) {
        const u32 pass = n / t->ng, i = n - pass * t->ng;
        const int dark = (int)pass < passes - 1;
        float ox = 0, oy2 = 0;
        if (dark) {
            const float d = wf(shadow[3]) * (pass ? 0.2f : -0.2f);
            ox = (wf(shadow[1]) + d) * p->scale, oy2 = (wf(shadow[2]) + d) * p->scale;
        }
        const GlyphPos *gp = &t->g[i];
        if (first && gp->y + oy < t->y0) continue;
        if (t->multiline && !t->autosize && !t->vauto && gp->y + oy > t->y1 + 1.f) continue;
        float want = gp->size * sy;
        u32 ns = font_rec(p, gp->font)[1], pick = ns - 1;
        for (u32 k = 0; k < ns; k++)
            if (wf(font_size(p, gp->font, k)[0]) >= want * 0.94f) {
                pick = k;
                break;
            }
        const u32 *sz = font_size(p, gp->font, pick);
        const u32 *g = glyph_any(p, gp->font, &sz, gp->gi);
        if (!g || wf(g[4]) <= 0) continue;
        float k = gp->size / wf(sz[0]);
        float bx = t->x0 + gp->x, by = oy + gp->y;
        SwfQuad q;
        q.img = (int)(page + g[10]);
        q.u0 = wf(g[6]), q.v0 = wf(g[7]), q.u1 = wf(g[8]), q.v1 = wf(g[9]);
        q.axis = (u8)upright;
        if (upright) {
            float px = m[0] * bx + m[4], py = floorf(m[3] * by + m[5] + 0.5f), kx = k * sx, ky = k * sy;
            if (fabsf(kx - 1.f) < 0.04f && fabsf(ky - 1.f) < 0.04f) kx = ky = 1.f, px = floorf(px * 4.f + 0.5f) * 0.25f;
            float x0 = px + wf(g[2]) * kx, y0 = py + wf(g[3]) * ky, x1 = x0 + wf(g[4]) * kx, y1 = y0 + wf(g[5]) * ky;
            x0 += ox, x1 += ox, y0 += oy2, y1 += oy2;
            if (x1 <= clip[0] || x0 >= clip[2] || y1 <= clip[1] || y0 >= clip[3]) continue;
            if (x0 < clip[0] - 2.f || x1 > clip[2] + 2.f) continue;
            q.x[0] = q.x[3] = x0, q.x[1] = q.x[2] = x1;
            q.y[0] = q.y[1] = y0, q.y[2] = q.y[3] = y1;
            if (y0 < clip[1]) q.v0 += (clip[1] - y0) / (y1 - y0) * (q.v1 - q.v0), q.y[0] = q.y[1] = clip[1];
            if (y1 > clip[3]) q.v1 -= (y1 - clip[3]) / (y1 - y0) * (wf(g[9]) - wf(g[7])), q.y[2] = q.y[3] = clip[3];
        } else {
            float x0 = bx + wf(g[2]) * k, y0 = by + wf(g[3]) * k, x1 = x0 + wf(g[4]) * k, y1 = y0 + wf(g[5]) * k;
            const float xs[4] = {x0, x1, x1, x0}, ys[4] = {y0, y0, y1, y1};
            for (int j = 0; j < 4; j++) {
                q.x[j] = m[0] * xs[j] + m[2] * ys[j] + m[4] + ox;
                q.y[j] = m[1] * xs[j] + m[3] * ys[j] + m[5] + oy2;
            }
        }
        u32 col = 0;
        for (int j = 0; j < 3; j++) {
            float v = (float)(gp->rgb >> (j * 8) & 255u) / 255.f * mul[j] + add[j];
            v = v < 0 ? 0 : v > 1 ? 1 : v;
            col |= (u32)(v * 255.f + 0.5f) << (j * 8);
        }
        float qa = a;
        if (dark) {
            col = shadow[0] & 0xFFFFFFu;
            qa = wf(shadow[4]) * 0.5f;
            qa = (qa > 1 ? 1 : qa) * a * (float)(shadow[0] >> 24) / 255.f;
        }
        q.add = 0;
        q.rgba = col | (u32)(qa * 255.f + 0.5f) << 24;
        p->quads++;
        emit(user, &q);
    }
}

/* ---- script side -------------------------------------------------------------------------------------------------- */
static Val align_val(P *p, u8 a) { return V_str(a == 1 ? p->a.right : a == 2 ? p->a.center : p->a.left); }
/* The text as HTML, with the formats it has now. */
static Val html_of(P *p, const Text *t) {
    static const char *const al[] = {"left", "right", "center", "justify"};
    if (!t->len) return V_str(swfi_cstr(p, ""));
    size_t cap = 64 + t->len * 6, n = 0;
    for (u32 i = 0; i < t->nrun; i++) cap += 320;
    for (u32 i = 0; i < t->len; i++) cap += t->s[i] == '\n' ? 320 : 0;
    char *b = malloc(cap);
    if (!b) return V_str(swfi_cstr(p, ""));
    int open = 0;
    for (u32 i = 0; i < t->nrun; i++) {
        const Run *r = &t->run[i];
        const Fmt *f = &r->f;
        char font[200];
        const u32 c = rgb_swap(f->rgb);
        if (!r->len) continue;
        snprintf(font, sizeof font, "<font face=\"%.80s\" size=\"%g\" color=\"#%06x\" letterSpacing=\"%g\">", (const char *)PAK(p, font_rec(p, f->font)[0]),
                 (double)f->size, (unsigned)c, (double)f->spacing);
        for (u32 k = r->at, in = 0; k < r->at + r->len; k++) {
            const char ch = t->s[k];
            if (ch == '\n') {
                if (!open) n += (size_t)snprintf(b + n, cap - n, "<p align=\"%s\">", al[f->align & 3]);
                n += (size_t)snprintf(b + n, cap - n, "%s</p>", in ? "</font>" : "");
                open = 0, in = 0;
                continue;
            }
            if (!open) n += (size_t)snprintf(b + n, cap - n, "<p align=\"%s\">", al[f->align & 3]), open = 1;
            if (!in) n += (size_t)snprintf(b + n, cap - n, "%s", font), in = 1;
            const char *e = ch == '<' ? "&lt;" : ch == '>' ? "&gt;" : ch == '&' ? "&amp;" : NULL;
            if (e) n += (size_t)snprintf(b + n, cap - n, "%s", e);
            else b[n++] = ch;
            if (k + 1 == r->at + r->len || t->s[k + 1] == '\n') n += (size_t)snprintf(b + n, cap - n, "</font>"), in = 0;
        }
    }
    if (open) n += (size_t)snprintf(b + n, cap - n, "</p>");
    b[n] = 0;
    Val v = V_str(swfi_cstr(p, b));
    free(b);
    return v;
}
int swfi_text_get_prop(P *p, Clip *c, Str *k, Val *out) {
    Text *t = c->tx;
    if (k == p->a.text) *out = V_str(swfi_cstr(p, t->s ? t->s : ""));
    else if (k == p->a.htmlText) *out = html_of(p, t);
    else if (k == p->a.length) *out = V_num(t->len);
    else if (k == p->a.textColor) *out = V_num(rgb_swap(t->nrun ? t->run[0].f.rgb : t->def.rgb));
    else if (k == p->a.textWidth || k == p->a.textHeight || k == p->a.numLines || k == p->a.maxscroll || k == p->a.bottomScroll) {
        if (t->dirty) swfi_text_layout(p, t);
        u32 fit = 0;
        for (u32 i = 0; i < t->nln; i++)
            if (t->ln[i].y + t->ln[i].asc <= t->y1 - t->y0) fit++;
        if (!fit) fit = 1;
        *out = V_num(k == p->a.textWidth ? t->tw : k == p->a.textHeight ? t->th : k == p->a.numLines ? (double)t->nln :
                     k == p->a.maxscroll ? (double)(t->nln > fit ? t->nln - fit + 1 : 1) : (double)(t->scroll_line + (int)fit - 1));
    } else if (k == p->a._width || k == p->a._height) {
        if (t->dirty) swfi_text_layout(p, t);
        *out = V_num(k == p->a._width ? (t->x1 - t->x0) * fabsf(c->xs) * 0.01f : (t->y1 - t->y0) * fabsf(c->ys) * 0.01f);
    } else if (k == p->a.autoSize) *out = V_str(t->autosize == 1 ? p->a.left : t->autosize == 2 ? p->a.center : t->autosize == 3 ? p->a.right : p->a.none);
    else if (k == p->a.textAutoSize) *out = V_str(t->shrink ? p->a.shrink : p->a.none);
    else if (k == p->a.multiline) *out = V_bool(t->multiline);
    else if (k == p->a.wordWrap) *out = V_bool(t->wrap);
    else if (k == p->a.html) *out = V_bool(t->html);
    else if (k == p->a.scroll) *out = V_num(t->scroll_line);
    else if (k == p->a.verticalAutoSize) *out = V_str(t->vauto ? swfi_cstr(p, "top") : p->a.none);
    else if (k == p->a.verticalAlign) *out = V_str(swfi_cstr(p, t->valign == 1 ? "center" : t->valign == 2 ? "bottom" : "top"));
    else return 0;
    return 1;
}
int swfi_text_set_prop(P *p, Clip *c, Str *k, Val v) {
    Text *t = c->tx;
    if (k == p->a.text) {
        if (v.t != SWF_UNDEF) swfi_text_set(p, c, swfi_tostr(p, v)->c, 0);
    } else if (k == p->a.htmlText) {
        swfi_text_set(p, c, v.t != SWF_UNDEF ? swfi_tostr(p, v)->c : "", 1);
    }
    else if (k == p->a.textColor) {
        u32 rgb = rgb_swap((u32)swfi_int(p, v) & 0xFFFFFF);
        t->def.rgb = rgb;
        for (u32 i = 0; i < t->nrun; i++) t->run[i].f.rgb = rgb;
        t->dirty = 1;
    } else if (k == p->a._width || k == p->a._height) {
        double d = swfi_num(p, v);
        if (isnan(d)) return 1;
        if (k == p->a._width) t->x1 = t->x0 + (float)d / (fabsf(c->xs) > 0.01f ? fabsf(c->xs) * 0.01f : 1.f);
        else t->y1 = t->y0 + (float)d / (fabsf(c->ys) > 0.01f ? fabsf(c->ys) * 0.01f : 1.f);
        t->dirty = 1;
    } else if (k == p->a.autoSize) {
        if (v.t == SWF_BOOL) t->autosize = v.b ? 1 : 0;
        else {
            Str *s = swfi_tostr(p, v);
            t->autosize = s == p->a.left ? 1 : s == p->a.center ? 2 : s == p->a.right ? 3 : 0;
        }
        t->dirty = 1;
    } else if (k == p->a.textAutoSize) {
        Str *s = swfi_tostr(p, v);
        t->shrink = s == p->a.shrink || s == p->a.fit;
        t->dirty = 1;
    } else if (k == p->a.multiline) t->multiline = (u8)swfi_bool(p, v), t->dirty = 1;
    else if (k == p->a.wordWrap) t->wrap = (u8)swfi_bool(p, v), t->dirty = 1;
    else if (k == p->a.html) t->html = (u8)swfi_bool(p, v);
    else if (k == p->a.scroll) {
        t->scroll_line = swfi_int(p, v);
        if (t->scroll_line < 1) t->scroll_line = 1;
    } else if (k == p->a.verticalAutoSize) {
        Str *s = swfi_tostr(p, v);
        t->vauto = s != p->a.none && s != p->a.undefined;
        t->dirty = 1;
    } else if (k == p->a.verticalAlign) {
        const char *s = swfi_tostr(p, v)->c;
        t->valign = !strcmp(s, "center") ? 1 : !strcmp(s, "bottom") ? 2 : 0;
    } else
        return 0;
    return 1;
}

#define NATIVE(n) static Val n(P *p, Val self, int argc, const Val *argv, Obj *callee)
#define UNUSED (void)p, (void)self, (void)argc, (void)argv, (void)callee
#define ARG(i) ((i) < argc ? argv[i] : V_undef())

static Val fmt_obj(P *p, const Fmt *f) {
    Obj *o = swfi_alloc_obj(p, sizeof *o, K_OBJ, p->pTextFormat);
    swfi_put(p, o, p->a.font, V_str(swfi_cstr(p, (const char *)PAK(p, font_rec(p, f->font)[0]))), 0);
    swfi_put(p, o, p->a.size, V_num(f->size), 0);
    swfi_put(p, o, p->a.color, V_num(rgb_swap(f->rgb)), 0);
    swfi_put(p, o, p->a.align, align_val(p, f->align), 0);
    swfi_put(p, o, p->a.leading, V_num(f->leading), 0);
    swfi_put(p, o, p->a.letterSpacing, V_num(f->spacing), 0);
    swfi_put(p, o, p->a.leftMargin, V_num(f->lm), 0);
    swfi_put(p, o, p->a.rightMargin, V_num(f->rm), 0);
    swfi_put(p, o, p->a.indent, V_num(f->indent), 0);
    return V_obj(o);
}
static void fmt_apply(P *p, Fmt *f, Val o) {
    Val v;
#define TAKE(name) ((v = swfi_get(p, o, p->a.name, NULL)).t > SWF_NULL)
    if (TAKE(font)) f->font = (u16)font_index(p, swfi_tostr(p, v)->c, f->font);
    if (TAKE(size)) f->size = (float)swfi_num(p, v);
    if (TAKE(color)) f->rgb = rgb_swap((u32)swfi_int(p, v) & 0xFFFFFF);
    if (TAKE(align)) {
        Str *s = swfi_tostr(p, v);
        f->align = s == p->a.right ? 1 : s == p->a.center ? 2 : 0;
    }
    if (TAKE(leading)) f->leading = (float)swfi_num(p, v);
    if (TAKE(letterSpacing)) f->spacing = floorf((float)swfi_num(p, v)); /* whole px, as the real player does */
    if (TAKE(leftMargin)) f->lm = (float)swfi_num(p, v);
    if (TAKE(rightMargin)) f->rm = (float)swfi_num(p, v);
    if (TAKE(indent)) f->indent = (float)swfi_num(p, v);
#undef TAKE
    if (!(f->size >= 1.f)) f->size = 12.f;
    if (!isfinite(f->leading)) f->leading = 0;
    if (!isfinite(f->spacing)) f->spacing = 0;
    if (!isfinite(f->lm)) f->lm = 0;
    if (!isfinite(f->rm)) f->rm = 0;
    if (!isfinite(f->indent)) f->indent = 0;
}
static Text *self_text(Val self) {
    Clip *c = as_clip(self);
    return c && c->kind == 3 && !c->gone ? c->tx : NULL;
}
NATIVE(t_getformat) {
    UNUSED;
    Text *t = self_text(self);
    if (!t) return V_undef();
    const Run *r = argc && argv[0].t == SWF_NUM ? run_at(t, (u32)swfi_int(p, argv[0])) : t->nrun ? &t->run[0] : NULL;
    Val v = fmt_obj(p, r ? &r->f : &t->def);
    if (!argc) /* what differs along the text is null */
        for (u32 i = 1; i < t->nrun; i++) {
            const Fmt *a = &t->run[0].f, *b = &t->run[i].f;
            if (!t->run[i].len) continue;
#define MIXED(field, name) if (a->field != b->field) swfi_put(p, v.o, p->a.name, (Val){.t = SWF_NULL}, 0)
            MIXED(font, font);
            MIXED(size, size);
            MIXED(rgb, color);
            MIXED(align, align);
            MIXED(leading, leading);
            MIXED(spacing, letterSpacing);
#undef MIXED
        }
    return v;
}
NATIVE(t_getnewformat) { UNUSED; Text *t = self_text(self); return t ? fmt_obj(p, &t->def) : V_undef(); }
NATIVE(t_setformat) {
    UNUSED;
    Text *t = self_text(self);
    if (!t || !argc) return V_undef();
    Val f = argv[argc - 1];
    if (f.t != SWF_OBJ) return V_undef();
    if (argc == 3) { /* range: split runs at its ends */
        s32 a = swfi_int(p, argv[0]), b = swfi_int(p, argv[1]);
        u32 n = 0;
        Run *nr = calloc(t->nrun * 3 + 1, sizeof *nr);
        if (!nr) return V_undef();
        for (u32 i = 0; i < t->nrun; i++) {
            s32 s = (s32)t->run[i].at, e = s + (s32)t->run[i].len;
            s32 cut[4] = {s, a < s ? s : a > e ? e : a, b < s ? s : b > e ? e : b, e};
            for (int k = 0; k < 3; k++) {
                if (cut[k + 1] <= cut[k]) continue;
                nr[n] = t->run[i];
                nr[n].at = (u32)cut[k];
                nr[n].len = (u32)(cut[k + 1] - cut[k]);
                if (cut[k] >= a && cut[k + 1] <= b) fmt_apply(p, &nr[n].f, f);
                n++;
            }
        }
        if (n) {
            free(t->run);
            t->run = nr;
            t->nrun = n;
        } else
            free(nr);
    } else
        for (u32 i = 0; i < t->nrun; i++) fmt_apply(p, &t->run[i].f, f);
    if (argc == 1) fmt_apply(p, &t->def, f);
    t->dirty = 1;
    return V_undef();
}
NATIVE(t_setnewformat) { UNUSED; Text *t = self_text(self); if (t && ARG(0).t == SWF_OBJ) fmt_apply(p, &t->def, argv[0]); return V_undef(); }
NATIVE(t_linemetrics) {
    UNUSED;
    Text *t = self_text(self);
    if (!t) return V_undef();
    if (t->dirty) swfi_text_layout(p, t);
    u32 i = (u32)swfi_int(p, ARG(0));
    if (i >= t->nln) i = t->nln ? t->nln - 1 : 0;
    Line z = {0}, *l = t->nln ? &t->ln[i] : &z;
    Obj *o = swfi_newobj(p);
    swfi_put(p, o, p->a.x, V_num(l->x), 0);
    swfi_put(p, o, p->a.width, V_num(l->w), 0);
    swfi_put(p, o, p->a.height, V_num(l->asc + l->desc + l->lead), 0);
    swfi_put(p, o, p->a.ascent, V_num(l->asc), 0);
    swfi_put(p, o, p->a.descent, V_num(l->desc), 0);
    swfi_put(p, o, p->a.leading, V_num(l->lead), 0);
    return V_obj(o);
}
NATIVE(t_lineoffset) {
    UNUSED;
    Text *t = self_text(self);
    if (!t) return V_undef();
    if (t->dirty) swfi_text_layout(p, t);
    u32 i = (u32)swfi_int(p, ARG(0));
    return V_num(i < t->nln ? (double)t->ln[i].at : -1);
}
NATIVE(t_lineat) {
    UNUSED;
    Text *t = self_text(self);
    if (!t) return V_undef();
    if (t->dirty) swfi_text_layout(p, t);
    float y = (float)swfi_num(p, ARG(1)) - t->y0 - 2.f;
    for (u32 i = 0; i < t->nln; i++)
        if (y < t->ln[i].y + t->ln[i].asc + t->ln[i].desc + t->ln[i].lead) return V_num(i);
    return V_num(-1);
}
NATIVE(t_charbounds) {
    UNUSED;
    Text *t = self_text(self);
    if (!t) return V_undef();
    if (t->dirty) swfi_text_layout(p, t);
    u32 at = (u32)swfi_int(p, ARG(0));
    for (u32 i = 0; i < t->nln; i++)
        if (at < t->ln[i].at + t->ln[i].len || i + 1 == t->nln) {
            Obj *o = swfi_newobj(p);
            swfi_put(p, o, p->a.x, V_num(t->x0 + t->ln[i].x), 0);
            swfi_put(p, o, p->a.y, V_num(t->y0 + 2.f + t->ln[i].y), 0);
            swfi_put(p, o, p->a.width, V_num(8), 0);
            swfi_put(p, o, p->a.height, V_num(t->ln[i].asc + t->ln[i].desc), 0);
            swfi_put(p, o, swfi_cstr(p, "top"), V_num(t->y0 + 2.f + t->ln[i].y), 0);
            swfi_put(p, o, swfi_cstr(p, "bottom"), V_num(t->y0 + 2.f + t->ln[i].y + t->ln[i].asc + t->ln[i].desc), 0);
            return V_obj(o);
        }
    return V_undef();
}
NATIVE(t_append) {
    UNUSED;
    Clip *c = as_clip(self);
    Text *t = self_text(self);
    if (!t) return V_undef();
    size_t n = strlen(t->s) + swfi_tostr(p, ARG(0))->len + 1;
    char *b = malloc(n);
    if (!b) return V_undef();
    snprintf(b, n, "%s%s", t->s, swfi_tostr(p, ARG(0))->c);
    swfi_text_set(p, c, b, 0);
    free(b);
    return V_undef();
}
/* replaceText(from, to, new): the rest keeps its formats, the new text has the new-text format */
NATIVE(t_replace) {
    UNUSED;
    Text *t = self_text(self);
    if (!t || argc < 3) return V_undef();
    Text o = *t;
    s32 a = swfi_int(p, argv[0]), b = swfi_int(p, argv[1]), n = (s32)o.len;
    if (a < 0) return V_undef();
    a = a > n ? n : a;
    b = b < a ? a : b > n ? n : b;
    t->s = t->html_src = NULL;
    t->run = NULL;
    t->len = t->nrun = 0;
    t->dirty = 1;
    for (int side = 0; side < 2; side++) {
        for (u32 i = 0; i < o.nrun; i++) {
            s32 s = (s32)o.run[i].at, e = s + (s32)o.run[i].len;
            if (side ? s < b : e > a) { if (side) s = b; else e = a; }
            if (e > s) add_run(t, o.s + s, (u32)(e - s), &o.run[i].f);
        }
        if (!side) {
            Str *x = swfi_tostr(p, argv[2]);
            if (x->len) add_run(t, x->c, x->len, &t->def);
        }
    }
    if (!t->s) add_run(t, "", 0, &t->def);
    free(o.s);
    free(o.run);
    free(o.html_src);
    return V_undef();
}
NATIVE(t_remove) { UNUSED; Clip *c = as_clip(self); if (c) swfi_remove(p, c); return V_undef(); }
NATIVE(t_settext) { /* the movies replace this with their own (GlobalFunc.MaintainTextFormat) */
    UNUSED;
    Clip *c = as_clip(self);
    if (self_text(self)) swfi_text_set(p, c, swfi_tostr(p, ARG(0))->c, swfi_bool(p, ARG(1)));
    return V_undef();
}
NATIVE(n_nop) { UNUSED; return V_undef(); }
NATIVE(n_textformat) {
    UNUSED;
    Obj *o = swfi_alloc_obj(p, sizeof *o, K_OBJ, p->pTextFormat);
    Str *k[] = {p->a.font, p->a.size, p->a.color, p->a.bold, p->a.italic, p->a.underline};
    for (int i = 0; i < argc && i < 6; i++)
        if (argv[i].t > SWF_NULL) swfi_put(p, o, k[i], argv[i], 0);
    return V_obj(o);
}
void swfi_text_lib(P *p) {
    static const struct { const char *n; Nat f; } tf[] = {{"getTextFormat", t_getformat}, {"setTextFormat", t_setformat},
        {"getNewTextFormat", t_getnewformat}, {"setNewTextFormat", t_setnewformat}, {"getLineMetrics", t_linemetrics},
        {"getLineOffset", t_lineoffset}, {"getFirstCharInParagraph", t_lineoffset}, {"getLineIndexAtPoint", t_lineat},
        {"getCharBoundaries", t_charbounds}, {"appendText", t_append}, {"appendHtml", t_append}, {"removeTextField", t_remove},
        {"SetText", t_settext}, {"addListener", n_nop}, {"removeListener", n_nop}, {"setImageSubstitutions", n_nop},
        {"replaceText", t_replace}};
    for (size_t i = 0; i < sizeof tf / sizeof *tf; i++)
        swfi_put(p, p->pTextField, swfi_cstr(p, tf[i].n), V_obj(swfi_native(p, tf[i].f)), PF_DONTENUM);
    Obj *f = swfi_native(p, n_nop);
    swfi_put(p, f, p->a.prototype, V_obj(p->pTextField), PF_DONTENUM);
    swfi_put(p, p->global, swfi_cstr(p, "TextField"), V_obj(f), PF_DONTENUM);
    f = swfi_native(p, n_textformat);
    swfi_put(p, f, p->a.prototype, V_obj(p->pTextFormat), PF_DONTENUM);
    swfi_put(p, p->global, swfi_cstr(p, "TextFormat"), V_obj(f), PF_DONTENUM);
}
