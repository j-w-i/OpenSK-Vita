// SWF / Scaleform GFX reader + offline vector rasterizer (T-HUD). See swf.h.
#include "swf.h"

#include <osk/utf8.h>

#include <zlib.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>

namespace oska {

// ---- matrices -----------------------------------------------------------------------------------------------
SwfMatrix SwfMatrix::mul(const SwfMatrix &o) const {
    SwfMatrix r;
    r.a = a * o.a + c * o.b;
    r.b = b * o.a + d * o.b;
    r.c = a * o.c + c * o.d;
    r.d = b * o.c + d * o.d;
    r.tx = a * o.tx + c * o.ty + tx;
    r.ty = b * o.tx + d * o.ty + ty;
    return r;
}

SwfMatrix SwfMatrix::inverse() const {
    SwfMatrix r;
    float det = a * d - b * c;
    if (std::fabs(det) < 1e-12f) {
        r.a = r.d = 0;
        return r;
    }
    float id = 1.f / det;
    r.a = d * id;
    r.b = -b * id;
    r.c = -c * id;
    r.d = a * id;
    r.tx = -(r.a * tx + r.c * ty);
    r.ty = -(r.b * tx + r.d * ty);
    return r;
}

SwfCxform SwfCxform::mul_with(const SwfCxform &in) const {
    SwfCxform r;
    for (int i = 0; i < 4; i++) {
        r.mul[i] = mul[i] * in.mul[i];
        r.add[i] = mul[i] * in.add[i] + add[i];
    }
    return r;
}

// ---- bit reader ---------------------------------------------------------------------------------------------
namespace {

struct Bits {
    const u8 *p;
    size_t n;
    size_t bit = 0;  // absolute bit position
    bool bad = false;
    Bits(const u8 *data, size_t size) : p(data), n(size) {}
    void align() { bit = (bit + 7) & ~(size_t)7; }
    size_t pos() const { return bit >> 3; }
    void seek(size_t byte) { bit = byte * 8; }
    u32 ub(int nb) {
        u32 v = 0;
        for (int i = 0; i < nb; i++) {
            size_t B = bit >> 3;
            if (B >= n) {
                bad = true;
                return v;
            }
            v = (v << 1) | ((p[B] >> (7 - (bit & 7))) & 1u);
            bit++;
        }
        return v;
    }
    s32 sb(int nb) {
        if (nb == 0) return 0;
        u32 v = ub(nb);
        if (nb < 32 && (v >> (nb - 1)) & 1u) v |= ~0u << nb;
        return (s32)v;
    }
    float fb(int nb) { return (float)sb(nb) / 65536.f; }
    u8 u8_() {
        align();
        if (pos() >= n) {
            bad = true;
            return 0;
        }
        u8 v = p[pos()];
        bit += 8;
        return v;
    }
    u16 u16_() {
        u16 lo = u8_();
        return (u16)(lo | (u16)u8_() << 8);
    }
    s16 s16_() { return (s16)u16_(); }
    u32 u32_() {
        u32 lo = u16_();
        return lo | (u32)u16_() << 16;
    }
    std::string str() {
        align();
        std::string s;
        while (pos() < n && p[pos()]) {
            s.push_back((char)p[pos()]);
            bit += 8;
        }
        bit += 8;
        return s;
    }
    std::string pstr() {
        u8 l = u8_();
        std::string s;
        for (u8 i = 0; i < l && pos() < n; i++) {
            s.push_back((char)p[pos()]);
            bit += 8;
        }
        return s;
    }
    SwfRect rect() {
        align();
        int nb = (int)ub(5);
        SwfRect r;
        r.xmin = (float)sb(nb);
        r.xmax = (float)sb(nb);
        r.ymin = (float)sb(nb);
        r.ymax = (float)sb(nb);
        align();
        return r;
    }
    SwfMatrix matrix() {
        align();
        SwfMatrix m;
        if (ub(1)) {
            int nb = (int)ub(5);
            m.a = fb(nb);
            m.d = fb(nb);
        }
        if (ub(1)) {
            int nb = (int)ub(5);
            m.b = fb(nb);
            m.c = fb(nb);
        }
        int nb = (int)ub(5);
        m.tx = (float)sb(nb);
        m.ty = (float)sb(nb);
        align();
        return m;
    }
    SwfCxform cxform(bool alpha) {
        align();
        SwfCxform c;
        int has_add = (int)ub(1), has_mul = (int)ub(1), nb = (int)ub(4);
        int k = alpha ? 4 : 3;
        if (has_mul)
            for (int i = 0; i < k; i++) c.mul[i] = (float)sb(nb) / 256.f;
        if (has_add)
            for (int i = 0; i < k; i++) c.add[i] = (float)sb(nb);
        align();
        return c;
    }
    u32 rgb() {
        u32 r = u8_(), g = u8_(), b = u8_();
        return r | g << 8 | b << 16 | 0xff000000u;
    }
    u32 rgba() {
        u32 r = u8_(), g = u8_(), b = u8_(), a = u8_();
        return r | g << 8 | b << 16 | a << 24;
    }
};

bool read_fill(Bits &b, int shape_ver, SwfFill &f) {
    f.type = b.u8_();
    if (f.type == 0x00) {
        f.rgba = shape_ver >= 3 ? b.rgba() : b.rgb();
    } else if (f.type == 0x10 || f.type == 0x12 || f.type == 0x13) {
        f.m = b.matrix();
        b.align();
        f.spread = (u8)b.ub(2);
        b.ub(2);  // interpolation (linear RGB ignored)
        int n = (int)b.ub(4);
        for (int i = 0; i < n; i++) {
            SwfGradStop s;
            s.ratio = b.u8_();
            s.rgba = shape_ver >= 3 ? b.rgba() : b.rgb();
            f.stops.push_back(s);
        }
        if (f.type == 0x13) f.focal = (float)b.s16_() / 256.f;
    } else if (f.type >= 0x40 && f.type <= 0x43) {
        f.bitmap = b.u16_();
        f.m = b.matrix();
    } else {
        return false;
    }
    return !b.bad;
}

bool read_styles(Bits &b, int ver, std::vector<SwfFill> &fills, std::vector<SwfLine> &lines) {
    b.align();
    u32 nf = b.u8_();
    if (nf == 0xff && ver >= 2) nf = b.u16_();
    for (u32 i = 0; i < nf; i++) {
        SwfFill f;
        if (!read_fill(b, ver, f)) return false;
        fills.push_back(f);
    }
    u32 nl = b.u8_();
    if (nl == 0xff) nl = b.u16_();
    for (u32 i = 0; i < nl; i++) {
        SwfLine l;
        l.width = (float)b.u16_();
        if (ver == 4) {
            b.align();
            b.ub(2);  // start cap
            u32 join = b.ub(2);
            u32 has_fill = b.ub(1);
            b.ub(3);  // no h/v scale, pixel hinting
            b.ub(5);
            b.ub(1);  // no close
            b.ub(2);  // end cap
            if (join == 2) b.u16_();
            if (has_fill) {
                l.has_fill = true;
                if (!read_fill(b, ver, l.fill)) return false;
                l.rgba = l.fill.stops.empty() ? l.fill.rgba : l.fill.stops[0].rgba;
            } else {
                l.rgba = b.rgba();
            }
        } else {
            l.rgba = ver >= 3 ? b.rgba() : b.rgb();
        }
        lines.push_back(l);
    }
    return !b.bad;
}

// Shape records. with_styles=false: glyph SHAPE (fill style index 1 = the glyph).
bool read_shape_records(Bits &b, int ver, bool with_styles, std::vector<SwfFill> &fills, std::vector<SwfLine> &lines,
                        std::vector<SwfEdge> &edges) {
    s32 fill_base = 0, line_base = 0;
    if (with_styles && !read_styles(b, ver, fills, lines)) return false;
    b.align();
    int nfb = (int)b.ub(4), nlb = (int)b.ub(4);
    float x = 0, y = 0;
    s32 f0 = -1, f1 = -1, ln = -1;
    for (;;) {
        if (b.bad) return false;
        if (b.ub(1) == 0) {
            u32 flags = b.ub(5);
            if (flags == 0) break;
            bool new_styles = flags & 16, s_line = flags & 8, s_f1 = flags & 4, s_f0 = flags & 2, move = flags & 1;
            if (move) {
                int nb = (int)b.ub(5);
                x = (float)b.sb(nb);
                y = (float)b.sb(nb);
            }
            auto map = [&](u32 idx, s32 base) { return idx == 0 ? -1 : base + (s32)idx - 1; };
            if (s_f0) f0 = map(b.ub(nfb), fill_base);
            if (s_f1) f1 = map(b.ub(nfb), fill_base);
            if (s_line) ln = map(b.ub(nlb), line_base);
            if (new_styles && with_styles) {
                fill_base = (s32)fills.size();
                line_base = (s32)lines.size();
                if (!read_styles(b, ver, fills, lines)) return false;
                b.align();
                nfb = (int)b.ub(4);
                nlb = (int)b.ub(4);
                f0 = f1 = ln = -1;
            }
        } else if (b.ub(1)) {  // straight
            int nb = (int)b.ub(4) + 2;
            float dx = 0, dy = 0;
            if (b.ub(1)) {
                dx = (float)b.sb(nb);
                dy = (float)b.sb(nb);
            } else if (b.ub(1)) {
                dy = (float)b.sb(nb);
            } else {
                dx = (float)b.sb(nb);
            }
            SwfEdge e{x, y, x + dx * 0.5f, y + dy * 0.5f, x + dx, y + dy, false, f0, f1, ln};
            edges.push_back(e);
            x += dx;
            y += dy;
        } else {  // curved
            int nb = (int)b.ub(4) + 2;
            float cdx = (float)b.sb(nb), cdy = (float)b.sb(nb), adx = (float)b.sb(nb), ady = (float)b.sb(nb);
            SwfEdge e{x, y, x + cdx, y + cdy, x + cdx + adx, y + cdy + ady, true, f0, f1, ln};
            edges.push_back(e);
            x += cdx + adx;
            y += cdy + ady;
        }
    }
    return true;
}

struct Parser {
    SwfMovie &mv;
    std::string &err;
    Parser(SwfMovie &m, std::string &e) : mv(m), err(e) {}

    void place(std::map<u16, SwfPlace> &dl, Bits &b, int tag, size_t end) {
        if (tag == 4) {
            SwfPlace p;
            p.id = b.u16_();
            p.depth = b.u16_();
            p.m = b.matrix();
            if (b.pos() < end) p.cx = b.cxform(false);
            dl[p.depth] = p;
            return;
        }
        u8 f1 = b.u8_(), f2 = 0;
        if (tag == 70) f2 = b.u8_();
        u16 depth = b.u16_();
        bool move = f1 & 1, has_char = f1 & 2, has_m = f1 & 4, has_cx = f1 & 8, has_ratio = f1 & 16,
             has_name = f1 & 32, has_clip = f1 & 64;
        if (tag == 70 && ((f2 & 8) || ((f2 & 16) && has_char))) b.str();  // class name
        SwfPlace p;
        auto it = dl.find(depth);
        if (move && it != dl.end()) p = it->second;
        if (has_char) {
            u16 id = b.u16_();
            if (!move || it == dl.end() || it->second.id != id) {
                // A new character at this depth starts from the defaults.
                SwfPlace fresh;
                if (move && it != dl.end()) {
                    fresh.m = p.m;
                    fresh.cx = p.cx;
                    fresh.name = p.name;
                    fresh.clip_depth = p.clip_depth;
                }
                p = fresh;
            }
            p.id = id;
        }
        p.depth = depth;
        if (has_m) p.m = b.matrix();
        if (has_cx) p.cx = b.cxform(true);
        if (has_ratio) p.ratio = b.u16_();
        if (has_name) p.name = b.str();
        if (has_clip) p.clip_depth = b.u16_();
        bool known = true;
        if (f2 & 1) {
            p.filters.clear();
            p.shadow = 0;
            for (u8 n = b.u8_(); n && known; n--) {
                u8 k = b.u8_();
                p.filters.push_back(k);
                static const u8 fixed[8] = {23, 9, 15, 27, 0, 0, 80, 0};
                u32 skip = fixed[k & 7];
                if (k == 4 || k == 7) skip = b.u8_() * 5u + 19u;
                else if (k > 7 || k == 5) known = false;
                const size_t at = b.pos();
                if (k == 0 && at + 23 <= end) {
                    p.shadow = b.u32_();
                    const float blur = (float)(int)b.u32_() / 65536.f;
                    b.u32_();
                    const float ang = (float)(int)b.u32_() / 65536.f, dist = (float)(int)b.u32_() / 65536.f;
                    p.shadow_x = dist * cosf(ang), p.shadow_y = dist * sinf(ang), p.shadow_blur = blur;
                    p.shadow_strength = (float)b.u16_() / 256.f;
                }
                b.seek(at + skip);
            }
        }
        if ((f2 & 2) && known) p.blend = b.u8_();
        if ((f2 & 4) && known) b.u8_();  // cache as bitmap
        if ((f2 & 0x20) && known) p.visible = b.u8_() != 0;
        if ((f1 & 0x80) && known) {
            const bool wide = mv.version >= 6;
            b.u16_();
            wide ? b.u32_() : b.u16_();
            while (b.pos() + 2 < end) {
                u32 fl = wide ? b.u32_() : b.u16_();
                if (!fl) break;
                u32 n = b.u32_();
                size_t at = b.pos();
                if (at + n > end) break;
                if (fl & 0x40200u)
                    for (u32 i = 0; i < n; i++) p.construct.push_back(b.u8_());
                b.seek(at + n);
            }
        }
        if (p.id) dl[depth] = p;
    }

    bool tags(const u8 *data, size_t size, size_t pos, size_t end, SwfSprite &spr) {
        std::map<u16, SwfPlace> dl;
        std::string pending_label;
        while (pos + 2 <= end) {
            u16 h = (u16)(data[pos] | data[pos + 1] << 8);
            pos += 2;
            int tag = h >> 6;
            size_t len = h & 63;
            if (len == 63) {
                if (pos + 4 > end) return false;
                len = (size_t)data[pos] | (size_t)data[pos + 1] << 8 | (size_t)data[pos + 2] << 16 |
                      (size_t)data[pos + 3] << 24;
                pos += 4;
            }
            if (pos + len > end) {
                err = "tag " + std::to_string(tag) + " overruns its container";
                return false;
            }
            mv.tag_counts[(u16)tag]++;
            Bits b(data, pos + len);
            b.seek(pos);
            switch (tag) {
            case 0: pos = end; continue;
            case 1:  // ShowFrame
                spr.frames.push_back(dl);
                if (!pending_label.empty()) {
                    spr.labels[pending_label] = (u32)spr.frames.size() - 1;
                    pending_label.clear();
                }
                break;
            case 43: pending_label = b.str(); break;
            case 4:
            case 26:
            case 70: place(dl, b, tag, pos + len); break;
            case 5:
                b.u16_();
                dl.erase(b.u16_());
                break;
            case 28: dl.erase(b.u16_()); break;
            case 2:
            case 22:
            case 32:
            case 83: {
                SwfShape s;
                s.id = b.u16_();
                s.bounds = b.rect();
                int ver = tag == 2 ? 1 : tag == 22 ? 2 : tag == 32 ? 3 : 4;
                if (ver == 4) {
                    b.rect();
                    b.u8_();
                }
                if (!read_shape_records(b, ver, true, s.fills, s.lines, s.edges)) {
                    err = "bad shape " + std::to_string(s.id);
                    return false;
                }
                mv.shapes[s.id] = std::move(s);
                break;
            }
            case 39: {
                SwfSprite child;
                child.id = b.u16_();
                child.frame_count = b.u16_();
                if (!tags(data, size, pos + 4, pos + len, child)) return false;
                mv.sprites[child.id] = std::move(child);
                break;
            }
            case 48:
            case 75: font(b, tag, pos, pos + len); break;
            case 37: edit_text(b); break;
            case 11:
            case 33: static_text(b, tag == 33); break;
            case 78: {
                u16 id = b.u16_();
                mv.grids[id] = b.rect();
                break;
            }
            case 88: {
                u16 id = b.u16_();
                std::string n = b.str();
                if (mv.fonts.count(id)) mv.fonts[id].full_name = n;
                break;
            }
            case 56: {
                u16 n = b.u16_();
                for (u16 i = 0; i < n && !b.bad; i++) {
                    u16 id = b.u16_();
                    mv.exports[b.str()] = id;
                }
                break;
            }
            case 57:
            case 71: {
                std::string url = b.str();
                if (tag == 71) {
                    b.u8_();
                    b.u8_();
                }
                u16 n = b.u16_();
                for (u16 i = 0; i < n && !b.bad; i++) {
                    SwfImport im;
                    im.url = url;
                    im.id = b.u16_();
                    im.name = b.str();
                    mv.imports.push_back(im);
                }
                break;
            }
            case 1001: {
                SwfImage im;
                im.id = b.u16_();
                b.u16_();
                im.width = b.u16_();
                im.height = b.u16_();
                im.file = b.pstr();
                mv.images[im.id] = im;
                break;
            }
            case 1009: {
                SwfImage im;
                im.id = (u16)b.u32_();
                b.u16_();
                im.width = b.u16_();
                im.height = b.u16_();
                im.export_name = b.pstr();
                im.file = b.pstr();
                mv.images[im.id] = im;
                break;
            }
            case 12: case 59: {
                SwfActionBlock a;
                a.sprite = tag == 59 ? b.u16_() : spr.id;
                a.frame = (u32)spr.frames.size();
                a.init = tag == 59;
                size_t begin = pos + (tag == 59 ? 2 : 0);
                a.bytes.assign(data + begin, data + pos + len);
                mv.actions.push_back(std::move(a));
                break;
            }
            case 9: case 69: case 77: case 73: case 74: case 76: case 1000: case 1002: case 1003:
            case 1004: case 86: case 65: case 34: case 46: case 84: case 24: case 64:
                break;  // known, ignored
            default: mv.unknown_tags++; break;
            }
            pos += len;
        }
        if (spr.frames.empty()) spr.frames.push_back(dl);
        return true;
    }

    void font(Bits &b, int tag, size_t start, size_t end) {
        SwfFont f;
        f.font3 = tag == 75;
        f.id = b.u16_();
        u8 fl = b.u8_();
        bool has_layout = fl & 0x80, wide_off = fl & 0x08, wide_codes = fl & 0x04;
        f.italic = fl & 0x02;
        f.bold = fl & 0x01;
        b.u8_();  // language
        f.name = b.pstr();
        while (!f.name.empty() && f.name.back() == 0) f.name.pop_back();
        u16 n = b.u16_();
        size_t table = b.pos();
        std::vector<u32> offs(n);
        for (u16 i = 0; i < n; i++) offs[i] = wide_off ? b.u32_() : b.u16_();
        u32 code_off = n ? (wide_off ? b.u32_() : b.u16_()) : 0;
        f.glyphs.resize(n);
        for (u16 i = 0; i < n; i++) {
            Bits gb(b.p, end);
            gb.seek(table + offs[i]);
            std::vector<SwfFill> fills;
            std::vector<SwfLine> lines;
            read_shape_records(gb, 1, false, fills, lines, f.glyphs[i].edges);
        }
        if (n) {
            b.seek(table + code_off);
            for (u16 i = 0; i < n; i++) f.glyphs[i].code = wide_codes ? b.u16_() : b.u8_();
        }
        if (has_layout) {
            f.ascent = b.u16_();
            f.descent = b.u16_();
            f.leading = b.s16_();
            for (u16 i = 0; i < n; i++) f.glyphs[i].advance = b.s16_();
            for (u16 i = 0; i < n; i++) f.glyphs[i].bounds = b.rect();
            u16 nk = b.u16_();
            for (u16 i = 0; i < nk && !b.bad; i++) {
                u32 c1 = wide_codes ? b.u16_() : b.u8_();
                u32 c2 = wide_codes ? b.u16_() : b.u8_();
                f.kerning[c1 << 16 | c2] = b.s16_();
            }
        }
        (void)start;
        mv.fonts[f.id] = std::move(f);
    }

    void edit_text(Bits &b) {
        SwfEditText t;
        t.id = b.u16_();
        t.bounds = b.rect();
        u8 f1 = b.u8_(), f2 = b.u8_();
        bool has_text = f1 & 0x80, has_color = f1 & 0x04, has_max = f1 & 0x02, has_font = f1 & 0x01;
        t.word_wrap = f1 & 0x40;
        t.multiline = f1 & 0x20;
        bool has_class = f2 & 0x80, has_layout = f2 & 0x20;
        t.html = f2 & 0x02;
        if (has_font) t.font = b.u16_();
        if (has_class) t.font_class = b.str();
        if (has_font || has_class) t.height = b.u16_();
        if (has_color) t.rgba = b.rgba();
        if (has_max) b.u16_();
        if (has_layout) {
            t.align = b.u8_();
            t.left_margin = b.u16_();
            t.right_margin = b.u16_();
            t.indent = b.u16_();
            t.leading = b.s16_();
        }
        t.var = b.str();
        if (has_text) t.text = b.str();
        if (t.html) {  // first <font> run's letterSpacing / kerning (the HUD fields use one run)
            size_t ls = t.text.find("letterSpacing=\"");
            if (ls != std::string::npos) t.letter_spacing = (float)atof(t.text.c_str() + ls + 15);
            size_t kn = t.text.find("kerning=\"");
            if (kn != std::string::npos) t.kerning = t.text[kn + 9] == '1';
        }
        mv.edit_texts[t.id] = t;
    }

    void static_text(Bits &b, bool rgba) {
        SwfText t;
        t.id = b.u16_();
        t.bounds = b.rect();
        t.m = b.matrix();
        int gbits = b.u8_(), abits = b.u8_();
        SwfTextRecord cur;
        for (;;) {
            b.align();
            u32 first = b.ub(8);
            if (first == 0 || b.bad) break;
            bool has_font = first & 8, has_color = first & 4, has_y = first & 2, has_x = first & 1;
            if (has_font) cur.font = b.u16_();
            if (has_color) cur.rgba = rgba ? b.rgba() : b.rgb();
            if (has_x) cur.x = b.s16_();
            if (has_y) cur.y = b.s16_();
            if (has_font) cur.height = b.u16_();
            u8 gc = b.u8_();
            SwfTextRecord r = cur;
            r.glyphs.clear();
            float adv = 0;
            for (u8 i = 0; i < gc; i++) {
                u32 gi = b.ub(gbits);
                float a = (float)b.sb(abits);
                r.glyphs.push_back({gi, a});
                adv += a;
            }
            t.records.push_back(r);
            cur.x += adv;
        }
        mv.texts[t.id] = t;
    }
};

}  // namespace

bool swf_parse(const u8 *data, size_t size, SwfMovie &out, std::string &err) {
    if (size < 8) {
        err = "too small";
        return false;
    }
    char sig[4] = {(char)data[0], (char)data[1], (char)data[2], 0};
    bool zlib = !strcmp(sig, "CWS") || !strcmp(sig, "CFX");
    bool plain = !strcmp(sig, "FWS") || !strcmp(sig, "GFX");
    if (!zlib && !plain) {
        err = std::string("unsupported signature ") + sig;
        return false;
    }
    out.version = data[3];
    u32 total = (u32)data[4] | (u32)data[5] << 8 | (u32)data[6] << 16 | (u32)data[7] << 24;
    std::vector<u8> body;
    if (zlib) {
        body.resize(total > 8 ? total - 8 : 0);
        uLongf dl = (uLongf)body.size();
        int r = uncompress(body.data(), &dl, data + 8, (uLong)(size - 8));
        if (r != Z_OK && r != Z_BUF_ERROR) {
            err = "zlib error " + std::to_string(r);
            return false;
        }
        body.resize(dl);
    } else {
        body.assign(data + 8, data + size);
    }
    Bits b(body.data(), body.size());
    out.stage = b.rect();
    u16 rate = b.u16_();
    out.fps = (float)rate / 256.f;
    b.u16_();
    Parser p(out, err);
    return p.tags(body.data(), body.size(), b.pos(), body.size(), out.root);
}

// ---- DDS decode ---------------------------------------------------------------------------------------------
namespace {
void rgb565(u16 c, u8 *o) {
    o[0] = (u8)(((c >> 11) & 31) * 255 / 31);
    o[1] = (u8)(((c >> 5) & 63) * 255 / 63);
    o[2] = (u8)((c & 31) * 255 / 31);
}
void bc1_block(const u8 *b, u8 out[16][4], bool color_only) {
    u16 c0 = (u16)(b[0] | b[1] << 8), c1 = (u16)(b[2] | b[3] << 8);
    u8 pal[4][4];
    rgb565(c0, pal[0]);
    rgb565(c1, pal[1]);
    pal[0][3] = pal[1][3] = 255;
    if (c0 > c1 || color_only) {
        for (int i = 0; i < 3; i++) {
            pal[2][i] = (u8)((2 * pal[0][i] + pal[1][i]) / 3);
            pal[3][i] = (u8)((pal[0][i] + 2 * pal[1][i]) / 3);
        }
        pal[2][3] = pal[3][3] = 255;
    } else {
        for (int i = 0; i < 3; i++) pal[2][i] = (u8)((pal[0][i] + pal[1][i]) / 2);
        pal[2][3] = 255;
        pal[3][0] = pal[3][1] = pal[3][2] = pal[3][3] = 0;
    }
    u32 idx = (u32)b[4] | (u32)b[5] << 8 | (u32)b[6] << 16 | (u32)b[7] << 24;
    for (int i = 0; i < 16; i++) memcpy(out[i], pal[(idx >> (2 * i)) & 3], 4);
}
}  // namespace

bool swf_decode_dds(const u8 *d, size_t size, SwfBitmap &out, std::string &err) {
    if (size < 128 || memcmp(d, "DDS ", 4) != 0) {
        err = "not a DDS";
        return false;
    }
    auto rd = [&](size_t o) { return (u32)d[o] | (u32)d[o + 1] << 8 | (u32)d[o + 2] << 16 | (u32)d[o + 3] << 24; };
    u32 h = rd(12), w = rd(16), pf_flags = rd(80), fourcc = rd(84), bits = rd(88);
    out.w = w;
    out.h = h;
    out.rgba.assign((size_t)w * h * 4, 0);
    const u8 *p = d + 128;
    size_t avail = size - 128;
    if (pf_flags & 4) {
        int kind = fourcc == 0x31545844 ? 1 : fourcc == 0x33545844 ? 2 : fourcc == 0x35545844 ? 3 : 0;
        if (!kind) {
            err = "unsupported fourcc";
            return false;
        }
        size_t bsz = kind == 1 ? 8 : 16;
        u32 bw = (w + 3) / 4, bh = (h + 3) / 4;
        if (avail < (size_t)bw * bh * bsz) {
            err = "truncated";
            return false;
        }
        for (u32 by = 0; by < bh; by++)
            for (u32 bx = 0; bx < bw; bx++) {
                const u8 *blk = p + ((size_t)by * bw + bx) * bsz;
                u8 px[16][4];
                bc1_block(kind == 1 ? blk : blk + 8, px, kind != 1);
                if (kind == 2) {
                    for (int i = 0; i < 16; i++) px[i][3] = (u8)(((blk[i / 2] >> ((i & 1) * 4)) & 15) * 17);
                } else if (kind == 3) {
                    u8 a0 = blk[0], a1 = blk[1], pal[8];
                    pal[0] = a0;
                    pal[1] = a1;
                    if (a0 > a1)
                        for (int i = 1; i < 7; i++) pal[i + 1] = (u8)(((7 - i) * a0 + i * a1) / 7);
                    else {
                        for (int i = 1; i < 5; i++) pal[i + 1] = (u8)(((5 - i) * a0 + i * a1) / 5);
                        pal[6] = 0;
                        pal[7] = 255;
                    }
                    u64 bitsA = 0;
                    for (int i = 0; i < 6; i++) bitsA |= (u64)blk[2 + i] << (8 * i);
                    for (int i = 0; i < 16; i++) px[i][3] = pal[(bitsA >> (3 * i)) & 7];
                }
                for (int i = 0; i < 16; i++) {
                    u32 x = bx * 4 + (i & 3), y = by * 4 + (i >> 2);
                    if (x < w && y < h) memcpy(&out.rgba[((size_t)y * w + x) * 4], px[i], 4);
                }
            }
        return true;
    }
    if ((pf_flags & 0x40) && (bits == 32 || bits == 24)) {
        u32 rm = rd(92), gm = rd(96), bm = rd(100), am = (pf_flags & 1) ? rd(104) : 0;
        size_t bpp = bits / 8;
        if (avail < (size_t)w * h * bpp) {
            err = "truncated";
            return false;
        }
        auto ext = [](u32 v, u32 m) -> u8 {
            if (!m) return 255;
            int sh = 0;
            while (!((m >> sh) & 1)) sh++;
            u32 mx = m >> sh;
            return (u8)(((v & m) >> sh) * 255 / mx);
        };
        for (size_t i = 0; i < (size_t)w * h; i++) {
            u32 v = 0;
            for (size_t k = 0; k < bpp; k++) v |= (u32)p[i * bpp + k] << (8 * k);
            out.rgba[i * 4 + 0] = ext(v, rm);
            out.rgba[i * 4 + 1] = ext(v, gm);
            out.rgba[i * 4 + 2] = ext(v, bm);
            out.rgba[i * 4 + 3] = am ? ext(v, am) : 255;
        }
        return true;
    }
    err = "unsupported pixel format";
    return false;
}

// ---- rasterizer ---------------------------------------------------------------------------------------------
namespace {

struct Seg {
    float x0, y0, x1, y1;
    int dir;  // +1 / -1 winding contribution
};

void flatten(const SwfEdge &e, const SwfMatrix &m, bool reverse, std::vector<Seg> &out) {
    float x0, y0, cx, cy, x1, y1;
    m.apply(e.x0, e.y0, x0, y0);
    m.apply(e.cx, e.cy, cx, cy);
    m.apply(e.x1, e.y1, x1, y1);
    auto push = [&](float ax, float ay, float bx, float by) {
        if (reverse)
            out.push_back({bx, by, ax, ay, 0});
        else
            out.push_back({ax, ay, bx, by, 0});
    };
    if (!e.quad) {
        push(x0, y0, x1, y1);
        return;
    }
    float dd = std::fabs(x0 - 2 * cx + x1) + std::fabs(y0 - 2 * cy + y1);
    int n = std::max(1, std::min(64, (int)std::ceil(std::sqrt(dd * 2.f))));
    float px = x0, py = y0;
    for (int i = 1; i <= n; i++) {
        float t = (float)i / n, u = 1 - t;
        float qx = u * u * x0 + 2 * u * t * cx + t * t * x1;
        float qy = u * u * y0 + 2 * u * t * cy + t * t * y1;
        push(px, py, qx, qy);
        px = qx;
        py = qy;
    }
}

// Non-zero coverage of a set of directed segments: cov[w*h] in 0..1.
void coverage(const std::vector<Seg> &segs, int W, int H, int S, std::vector<float> &cov, int &bx0, int &by0, int &bx1,
              int &by1) {
    float minx = 1e30f, miny = 1e30f, maxx = -1e30f, maxy = -1e30f;
    for (auto &s : segs) {
        minx = std::min({minx, s.x0, s.x1});
        maxx = std::max({maxx, s.x0, s.x1});
        miny = std::min({miny, s.y0, s.y1});
        maxy = std::max({maxy, s.y0, s.y1});
    }
    bx0 = std::max(0, (int)std::floor(minx));
    by0 = std::max(0, (int)std::floor(miny));
    bx1 = std::min(W, (int)std::ceil(maxx) + 1);
    by1 = std::min(H, (int)std::ceil(maxy) + 1);
    if (bx0 >= bx1 || by0 >= by1) return;
    int bw = bx1 - bx0;
    cov.assign((size_t)bw * (by1 - by0), 0.f);
    std::vector<std::pair<float, int>> xs;
    std::vector<float> row((size_t)bw * S);
    float inv = 1.f / (S * S);
    for (int py = by0; py < by1; py++) {
        for (int sy = 0; sy < S; sy++) {
            float y = py + (sy + 0.5f) / S;
            xs.clear();
            for (auto &s : segs) {
                if (s.y0 == s.y1) continue;
                float ya = s.y0, yb = s.y1;
                int dir = 1;
                if (ya > yb) {
                    std::swap(ya, yb);
                    dir = -1;
                }
                if (y < ya || y >= yb) continue;
                float t = (y - s.y0) / (s.y1 - s.y0);
                xs.push_back({s.x0 + t * (s.x1 - s.x0), dir});
            }
            if (xs.empty()) continue;
            std::sort(xs.begin(), xs.end());
            int wind = 0;
            for (size_t i = 0; i + 1 < xs.size(); i++) {
                wind += xs[i].second;
                if (!wind) continue;
                // sample columns with centre in [xs[i], xs[i+1])
                float xa = (xs[i].first - bx0) * S - 0.5f, xb = (xs[i + 1].first - bx0) * S - 0.5f;
                int ca = std::max(0, (int)std::ceil(xa)), cb = std::min(bw * S - 1, (int)std::ceil(xb) - 1);
                for (int c = ca; c <= cb; c++) row[c] += 1.f;
            }
        }
        float *dst = &cov[(size_t)(py - by0) * bw];
        for (int x = 0; x < bw; x++) {
            float sum = 0;
            for (int k = 0; k < S; k++) sum += row[(size_t)x * S + k];
            dst[x] = std::min(1.f, sum * inv);
        }
        std::fill(row.begin(), row.end(), 0.f);
    }
}

struct Painter {
    SwfCanvas &cv;
    const std::vector<float> *mask;  // optional clip coverage (w*h)
    SwfCxform cx;
    void blend(int x, int y, float c, const float rgba[4]) {
        if (c <= 0) return;
        if (mask) c *= (*mask)[(size_t)y * cv.w + x];
        if (c <= 0) return;
        float r = rgba[0] * cx.mul[0] + cx.add[0] / 255.f, g = rgba[1] * cx.mul[1] + cx.add[1] / 255.f,
              b = rgba[2] * cx.mul[2] + cx.add[2] / 255.f, a = rgba[3] * cx.mul[3] + cx.add[3] / 255.f;
        r = std::clamp(r, 0.f, 1.f);
        g = std::clamp(g, 0.f, 1.f);
        b = std::clamp(b, 0.f, 1.f);
        a = std::clamp(a, 0.f, 1.f) * c;
        float *d = &cv.px[((size_t)y * cv.w + x) * 4];
        d[0] = r * a + d[0] * (1 - a);
        d[1] = g * a + d[1] * (1 - a);
        d[2] = b * a + d[2] * (1 - a);
        d[3] = a + d[3] * (1 - a);
    }
};

void unpack(u32 c, float o[4]) {
    for (int i = 0; i < 4; i++) o[i] = (float)((c >> (8 * i)) & 255) / 255.f;
}

void grad_color(const SwfFill &f, float t, float o[4]) {
    if (f.stops.empty()) {
        unpack(f.rgba, o);
        return;
    }
    if (f.spread == 1) {
        t = std::fmod(std::fabs(t), 2.f);
        if (t > 1) t = 2 - t;
    } else if (f.spread == 2) {
        t = t - std::floor(t);
    }
    float r = std::clamp(t, 0.f, 1.f) * 255.f;
    if (r <= f.stops.front().ratio) {
        unpack(f.stops.front().rgba, o);
        return;
    }
    for (size_t i = 1; i < f.stops.size(); i++) {
        if (r <= f.stops[i].ratio) {
            float a[4], b[4];
            unpack(f.stops[i - 1].rgba, a);
            unpack(f.stops[i].rgba, b);
            float span = (float)(f.stops[i].ratio - f.stops[i - 1].ratio);
            float k = span > 0 ? (r - f.stops[i - 1].ratio) / span : 1.f;
            for (int j = 0; j < 4; j++) o[j] = a[j] + (b[j] - a[j]) * k;
            return;
        }
    }
    unpack(f.stops.back().rgba, o);
}

void fill_region(SwfCanvas &cv, const std::vector<Seg> &segs, const SwfFill &f, const SwfMatrix &m, Painter &pt,
                 SwfResolver &res, const SwfMovie &mv, int S) {
    if (segs.empty()) return;
    std::vector<float> cov;
    int x0, y0, x1, y1;
    coverage(segs, cv.w, cv.h, S, cov, x0, y0, x1, y1);
    if (x0 >= x1 || y0 >= y1) return;
    int bw = x1 - x0;
    float solid[4];
    unpack(f.rgba, solid);
    // Paint space: gradient (-16384..16384 square) / bitmap pixels, from canvas pixels via inverse(m * f.m).
    SwfMatrix inv = m.mul(f.m).inverse();
    const SwfBitmap *bmp = (f.type >= 0x40) ? res.bitmap(mv, f.bitmap) : nullptr;
    if (f.type >= 0x40 && !bmp) return;
    bool smooth = f.type == 0x40 || f.type == 0x41, clamp_bmp = f.type == 0x41 || f.type == 0x43;
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++) {
            float c = cov[(size_t)(y - y0) * bw + (x - x0)];
            if (c <= 0) continue;
            float col[4];
            if (f.type == 0x00) {
                memcpy(col, solid, sizeof col);
            } else {
                float u, v;
                inv.apply(x + 0.5f, y + 0.5f, u, v);
                if (f.type == 0x10) {
                    grad_color(f, (u + 16384.f) / 32768.f, col);
                } else if (f.type == 0x12 || f.type == 0x13) {
                    float nx = u / 16384.f, ny = v / 16384.f;
                    float t;
                    if (f.type == 0x13 && f.focal != 0) {
                        float fx = f.focal;  // focal point on the x axis
                        float dx = nx - fx, dy = ny;
                        // ray from focal point through (nx,ny) to the unit circle
                        float a = dx * dx + dy * dy, b = 2 * (fx * dx), cc = fx * fx - 1;
                        float disc = std::max(0.f, b * b - 4 * a * cc);
                        float s = a > 0 ? (-b + std::sqrt(disc)) / (2 * a) : 1.f;
                        t = s > 0 ? 1.f / s : 0.f;
                    } else {
                        t = std::sqrt(nx * nx + ny * ny);
                    }
                    grad_color(f, t, col);
                } else {
                    float bu = u, bv = v;
                    if (clamp_bmp) {
                        bu = std::clamp(bu, 0.f, (float)bmp->w - 0.001f);
                        bv = std::clamp(bv, 0.f, (float)bmp->h - 0.001f);
                    }
                    auto texel = [&](int tx, int ty, float o[4]) {
                        tx = ((tx % (int)bmp->w) + (int)bmp->w) % (int)bmp->w;
                        ty = ((ty % (int)bmp->h) + (int)bmp->h) % (int)bmp->h;
                        const u8 *p = &bmp->rgba[((size_t)ty * bmp->w + tx) * 4];
                        for (int i = 0; i < 4; i++) o[i] = p[i] / 255.f;
                    };
                    if (smooth) {
                        float fx = bu - 0.5f, fy = bv - 0.5f;
                        int ix = (int)std::floor(fx), iy = (int)std::floor(fy);
                        float ax = fx - ix, ay = fy - iy;
                        float t00[4], t10[4], t01[4], t11[4];
                        auto cl = [&](int v, int mx) { return clamp_bmp ? std::clamp(v, 0, mx - 1) : v; };
                        texel(cl(ix, bmp->w), cl(iy, bmp->h), t00);
                        texel(cl(ix + 1, bmp->w), cl(iy, bmp->h), t10);
                        texel(cl(ix, bmp->w), cl(iy + 1, bmp->h), t01);
                        texel(cl(ix + 1, bmp->w), cl(iy + 1, bmp->h), t11);
                        // premultiplied filtering
                        float pa = 0;
                        for (int i = 0; i < 4; i++) col[i] = 0;
                        float wts[4] = {(1 - ax) * (1 - ay), ax * (1 - ay), (1 - ax) * ay, ax * ay};
                        float *ts[4] = {t00, t10, t01, t11};
                        for (int k = 0; k < 4; k++) {
                            float a = ts[k][3] * wts[k];
                            for (int i = 0; i < 3; i++) col[i] += ts[k][i] * a;
                            pa += a;
                        }
                        if (pa > 0)
                            for (int i = 0; i < 3; i++) col[i] /= pa;
                        col[3] = pa;
                    } else {
                        texel((int)std::floor(bu), (int)std::floor(bv), col);
                    }
                }
            }
            pt.blend(x, y, c, col);
        }
}

void stroke_segs(const std::vector<Seg> &path, float hw, std::vector<Seg> &out) {
    // Each segment becomes a CCW-consistent quad; joints get small octagons. Non-zero union of positive
    // windings gives the stroke area.
    auto poly = [&](const std::vector<std::pair<float, float>> &pts) {
        float area = 0;
        for (size_t i = 0; i < pts.size(); i++) {
            auto &a = pts[i], &b = pts[(i + 1) % pts.size()];
            area += a.first * b.second - b.first * a.second;
        }
        for (size_t i = 0; i < pts.size(); i++) {
            auto &a = pts[i], &b = pts[(i + 1) % pts.size()];
            if (area >= 0)
                out.push_back({a.first, a.second, b.first, b.second, 0});
            else
                out.push_back({b.first, b.second, a.first, a.second, 0});
        }
    };
    for (auto &s : path) {
        float dx = s.x1 - s.x0, dy = s.y1 - s.y0, l = std::sqrt(dx * dx + dy * dy);
        if (l < 1e-6f) continue;
        float nx = -dy / l * hw, ny = dx / l * hw;
        poly({{s.x0 + nx, s.y0 + ny}, {s.x1 + nx, s.y1 + ny}, {s.x1 - nx, s.y1 - ny}, {s.x0 - nx, s.y0 - ny}});
        std::vector<std::pair<float, float>> oct;
        for (int i = 0; i < 8; i++) {
            float a = (float)i * 0.7853982f;
            oct.push_back({s.x1 + std::cos(a) * hw, s.y1 + std::sin(a) * hw});
        }
        poly(oct);
    }
}

void draw_shape(SwfCanvas &cv, const SwfMovie &mv, const SwfShape &sh, const SwfMatrix &m, Painter &pt,
                SwfResolver &res, int S) {
    for (size_t fi = 0; fi < sh.fills.size(); fi++) {
        std::vector<Seg> segs;
        for (auto &e : sh.edges) {
            bool l = e.fill0 == (s32)fi, r = e.fill1 == (s32)fi;
            if (l == r) continue;
            flatten(e, m, l, segs);
        }
        fill_region(cv, segs, sh.fills[fi], m, pt, res, mv, S);
    }
    float scale = std::sqrt(std::fabs(m.a * m.d - m.b * m.c));
    for (size_t li = 0; li < sh.lines.size(); li++) {
        std::vector<Seg> path;
        for (auto &e : sh.edges)
            if (e.line == (s32)li) flatten(e, m, false, path);
        if (path.empty()) continue;
        float hw = std::max(0.5f, sh.lines[li].width * scale * 0.5f);
        std::vector<Seg> st;
        stroke_segs(path, hw, st);
        SwfFill f;
        if (sh.lines[li].has_fill)
            f = sh.lines[li].fill;
        else
            f.rgba = sh.lines[li].rgba;
        fill_region(cv, st, f, m, pt, res, mv, S);
    }
}

// Glyph fill (style 1 on either side) into Seg list.
void glyph_segs(const SwfGlyph &g, const SwfMatrix &m, std::vector<Seg> &segs) {
    for (auto &e : g.edges) {
        bool l = e.fill0 == 0, r = e.fill1 == 0;
        if (l == r) continue;
        flatten(e, m, l, segs);
    }
}

const SwfGlyph *find_glyph(const SwfFont &f, u32 code) {
    for (auto &g : f.glyphs)
        if (g.code == code) return &g;
    return nullptr;
}

void draw_string(SwfCanvas &cv, const SwfFont &font, const std::string &text, float x, float y, float height,
                 const SwfMatrix &m, const float col[4], Painter &pt, int S, float spacing = 0, bool kern = true) {
    float k = height / font.em();
    float pen = x;
    u32 prev = 0;
    const char *at = text.c_str(), *end = at + text.size();
    while (const u32 ch = osk_utf8_next(&at, end)) {
        const SwfGlyph *g = find_glyph(font, ch);
        if (!g) g = find_glyph(font, '?');
        if (!g) continue;
        if (prev && kern) {
            auto it = font.kerning.find(prev << 16 | ch);
            if (it != font.kerning.end()) pen += it->second * k;
        }
        SwfMatrix gm;
        gm.a = gm.d = k;
        gm.tx = pen;
        gm.ty = y;
        std::vector<Seg> segs;
        glyph_segs(*g, m.mul(gm), segs);
        std::vector<float> cov;
        int x0, y0, x1, y1;
        coverage(segs, cv.w, cv.h, S, cov, x0, y0, x1, y1);
        for (int yy = y0; yy < y1; yy++)
            for (int xx = x0; xx < x1; xx++) pt.blend(xx, yy, cov[(size_t)(yy - y0) * (x1 - x0) + (xx - x0)], col);
        pen += g->advance * k + spacing;
        prev = ch;
    }
}

float string_width(const SwfFont &font, const std::string &text, float height, float spacing = 0, bool kern = false) {
    float k = height / font.em(), w = 0;
    u32 prev = 0;
    const char *at = text.c_str(), *end = at + text.size();
    while (const u32 ch = osk_utf8_next(&at, end)) {
        const SwfGlyph *g = find_glyph(font, ch);
        if (!g) continue;
        if (prev && kern) {
            auto it = font.kerning.find(prev << 16 | ch);
            if (it != font.kerning.end()) w += it->second * k;
        }
        w += g->advance * k + spacing;
        prev = ch;
    }
    return w;
}

std::string strip_html(const std::string &s) {
    std::string o;
    bool tag = false;
    for (char c : s) {
        if (c == '<')
            tag = true;
        else if (c == '>')
            tag = false;
        else if (!tag)
            o.push_back(c);
    }
    return o;
}

struct DrawCtx {
    SwfResolver &res;
    const SwfDrawOpts &opt;
    int depth_guard = 0;
};

void draw_char(SwfCanvas &cv, const SwfMovie &mv, u16 id, const SwfMatrix &m, const SwfCxform &cx, u32 frame,
               const std::string &inst, DrawCtx &ctx, const std::vector<float> *mask);

void draw_sprite(SwfCanvas &cv, const SwfMovie &mv, const SwfSprite &sp, const SwfMatrix &m, const SwfCxform &cx,
                 u32 frame, DrawCtx &ctx, const std::vector<float> *mask) {
    if (sp.frames.empty()) return;
    const auto &dl = sp.frames[std::min<size_t>(frame, sp.frames.size() - 1)];
    // Clip layers: a placement with clip_depth masks depths (its depth, clip_depth].
    struct Clip {
        u16 lo, hi;
        std::vector<float> cov;
    };
    std::vector<Clip> clips;
    for (auto &kv : dl) {
        const SwfPlace &p = kv.second;
        if (std::find(ctx.opt.hide.begin(), ctx.opt.hide.end(), p.name) != ctx.opt.hide.end()) continue;
        SwfMatrix cm = m.mul(p.m);
        if (p.clip_depth) {
            SwfCanvas mc;
            mc.init(cv.w, cv.h);
            SwfCxform white;
            draw_char(mc, mv, p.id, cm, white, 0, p.name, ctx, nullptr);
            Clip c{p.depth, p.clip_depth, std::vector<float>((size_t)cv.w * cv.h)};
            for (size_t i = 0; i < c.cov.size(); i++) c.cov[i] = mc.px[i * 4 + 3];
            if (mask)
                for (size_t i = 0; i < c.cov.size(); i++) c.cov[i] *= (*mask)[i];
            clips.push_back(std::move(c));
            continue;
        }
        const std::vector<float> *mk = mask;
        for (auto &c : clips)
            if (p.depth > c.lo && p.depth <= c.hi) mk = &c.cov;
        u32 child_frame = 0;
        auto it = ctx.opt.child_frames.find(p.name);
        if (it != ctx.opt.child_frames.end()) child_frame = it->second;
        draw_char(cv, mv, p.id, cm, cx.mul_with(p.cx), child_frame, p.name, ctx, mk);
    }
}

void draw_char(SwfCanvas &cv, const SwfMovie &mv, u16 id, const SwfMatrix &m, const SwfCxform &cx, u32 frame,
               const std::string &inst, DrawCtx &ctx, const std::vector<float> *mask) {
    if (++ctx.depth_guard > 64) {
        ctx.depth_guard--;
        return;
    }
    const SwfMovie *owner = nullptr;
    u16 real = 0;
    int S = std::max(1, ctx.opt.samples);
    Painter pt{cv, mask, cx};
    if (auto s = mv.shapes.find(id); s != mv.shapes.end()) {
        draw_shape(cv, mv, s->second, m, pt, ctx.res, S);
    } else if (auto sp = mv.sprites.find(id); sp != mv.sprites.end()) {
        draw_sprite(cv, mv, sp->second, m, cx, frame, ctx, mask);
    } else if (auto et = mv.edit_texts.find(id); et != mv.edit_texts.end()) {
        const SwfEditText &t = et->second;
        std::string text = t.html ? strip_html(t.text) : t.text;
        auto ov = ctx.opt.texts.find(inst);
        if (ov == ctx.opt.texts.end() && !t.var.empty()) ov = ctx.opt.texts.find(t.var);
        if (ov != ctx.opt.texts.end()) text = ov->second;
        if (ctx.opt.translate && !text.empty() && text[0] == '$') {
            auto tr = ctx.opt.translate->find(text);
            if (tr != ctx.opt.translate->end()) text = tr->second;
        }
        const SwfMovie *fo = nullptr;
        const SwfFont *font = ctx.res.font(mv, t.font, &fo);
        if (font && !text.empty()) {
            float col[4];
            unpack(t.rgba, col);
            float sp = t.letter_spacing * 20.f;
            float w = string_width(*font, text, t.height, sp, t.kerning);
            float x = t.bounds.xmin + 40 + t.left_margin;  // 2 px gutter
            float avail = (t.bounds.xmax - t.bounds.xmin) - 80 - t.left_margin - t.right_margin;
            if (t.align == 1) x += avail - w;
            if (t.align == 2) x += (avail - w) * 0.5f;
            float base = t.bounds.ymin + 40 + font->ascent * t.height / font->em();
            draw_string(cv, *font, text, x, base, t.height, m, col, pt, S, sp, t.kerning);
        }
    } else if (auto tx = mv.texts.find(id); tx != mv.texts.end()) {
        const SwfText &t = tx->second;
        SwfMatrix tm = m.mul(t.m);
        for (auto &r : t.records) {
            const SwfMovie *fo = nullptr;
            const SwfFont *font = ctx.res.font(mv, r.font, &fo);
            if (!font) continue;
            float k = r.height / font->em(), pen = r.x;
            float col[4];
            unpack(r.rgba, col);
            for (auto &g : r.glyphs) {
                if (g.first < font->glyphs.size()) {
                    SwfMatrix gm;
                    gm.a = gm.d = k;
                    gm.tx = pen;
                    gm.ty = r.y;
                    std::vector<Seg> segs;
                    glyph_segs(font->glyphs[g.first], tm.mul(gm), segs);
                    std::vector<float> cov;
                    int x0, y0, x1, y1;
                    coverage(segs, cv.w, cv.h, S, cov, x0, y0, x1, y1);
                    for (int yy = y0; yy < y1; yy++)
                        for (int xx = x0; xx < x1; xx++)
                            pt.blend(xx, yy, cov[(size_t)(yy - y0) * (x1 - x0) + (xx - x0)], col);
                }
                pen += g.second;
            }
        }
    } else if (ctx.res.import_char(mv, id, &owner, &real) && owner) {
        draw_char(cv, *owner, real, m, cx, frame, inst, ctx, mask);
    }
    ctx.depth_guard--;
}

void grow(SwfRect &r, bool &any, float x, float y) {
    if (!any) {
        r.xmin = r.xmax = x;
        r.ymin = r.ymax = y;
        any = true;
        return;
    }
    r.xmin = std::min(r.xmin, x);
    r.xmax = std::max(r.xmax, x);
    r.ymin = std::min(r.ymin, y);
    r.ymax = std::max(r.ymax, y);
}

bool bounds_rec(const SwfMovie &mv, u16 id, const SwfMatrix &m, u32 frame, SwfResolver &res, SwfRect &r, bool &any,
                int guard) {
    if (guard > 64) return false;
    auto corners = [&](const SwfRect &b) {
        float xs[2] = {b.xmin, b.xmax}, ys[2] = {b.ymin, b.ymax};
        for (float x : xs)
            for (float y : ys) {
                float ox, oy;
                m.apply(x, y, ox, oy);
                grow(r, any, ox, oy);
            }
    };
    if (auto s = mv.shapes.find(id); s != mv.shapes.end()) {
        corners(s->second.bounds);
        return true;
    }
    if (auto et = mv.edit_texts.find(id); et != mv.edit_texts.end()) {
        corners(et->second.bounds);
        return true;
    }
    if (auto tx = mv.texts.find(id); tx != mv.texts.end()) {
        SwfMatrix tm = m.mul(tx->second.m);
        SwfRect b = tx->second.bounds;
        float xs[2] = {b.xmin, b.xmax}, ys[2] = {b.ymin, b.ymax};
        for (float x : xs)
            for (float y : ys) {
                float ox, oy;
                tm.apply(x, y, ox, oy);
                grow(r, any, ox, oy);
            }
        return true;
    }
    if (auto sp = mv.sprites.find(id); sp != mv.sprites.end()) {
        if (sp->second.frames.empty()) return true;
        const auto &dl = sp->second.frames[std::min<size_t>(frame, sp->second.frames.size() - 1)];
        for (auto &kv : dl) {
            if (kv.second.clip_depth) continue;
            bounds_rec(mv, kv.second.id, m.mul(kv.second.m), 0, res, r, any, guard + 1);
        }
        return true;
    }
    const SwfMovie *owner = nullptr;
    u16 real = 0;
    if (res.import_char(mv, id, &owner, &real) && owner)
        return bounds_rec(*owner, real, m, frame, res, r, any, guard + 1);
    return false;
}

}  // namespace

void swf_draw(SwfCanvas &cv, const SwfMovie &mv, u16 id, const SwfMatrix &m, const SwfCxform &cx, SwfResolver &res,
              const SwfDrawOpts &opt) {
    DrawCtx ctx{res, opt};
    draw_char(cv, mv, id, m, cx, opt.frame, "", ctx, nullptr);
}

bool swf_bounds(const SwfMovie &mv, u16 id, u32 frame, SwfResolver &res, SwfRect &out) {
    bool any = false;
    SwfMatrix m;
    bounds_rec(mv, id, m, frame, res, out, any, 0);
    return any;
}

void swf_raster_glyph(const SwfGlyph &g, const SwfMatrix &m, int w, int h, std::vector<float> &cov, int samples) {
    std::vector<Seg> segs;
    glyph_segs(g, m, segs);
    if (cov.size() != (size_t)w * h) cov.assign((size_t)w * h, 0.f);
    std::vector<float> c;
    int x0, y0, x1, y1;
    coverage(segs, w, h, samples, c, x0, y0, x1, y1);
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++) {
            float &d = cov[(size_t)y * w + x];
            d = std::max(d, c[(size_t)(y - y0) * (x1 - x0) + (x - x0)]);
        }
}

}  // namespace oska
