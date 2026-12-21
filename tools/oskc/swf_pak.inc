// osk-hud swf: one interface movie and everything it imports -> a runtime menu pak (.oswf) for engine/swf.
// Shapes and static texts are rasterised into an RGBA8 atlas at the size they are shown on the 960x544 screen, fonts into
// an A8 atlas at the sizes the movie uses; timelines, edit texts and script bytecode are copied. The layout is described
// in engine/swf/swf_pak.h. All little-endian, every offset from the start of the file.

struct SwfPak {
    Interface &ui;
    explicit SwfPak(Interface &u) : ui(u) { blob.resize(4); }

    std::vector<u8> blob;  // data section; offsets are relative to it until write() adds the header size
    std::map<std::string, u32> strs;
    std::map<std::string, u32> recs;  // deduplicated records
    static const u32 kHeader = 128;

    u32 off() {
        while (blob.size() & 7) blob.push_back(0);
        return (u32)blob.size() + kHeader;
    }
    u32 raw(const void *p, size_t n) {
        u32 o = off();
        const u8 *b = (const u8 *)p;
        blob.insert(blob.end(), b, b + n);
        return o;
    }
    u32 rec(const void *p, size_t n) {
        std::string key((const char *)p, n);
        auto it = recs.find(key);
        if (it != recs.end()) return it->second;
        return recs[key] = raw(p, n);
    }
    u32 str(const std::string &s) {
        auto it = strs.find(s);
        if (it != strs.end()) return it->second;
        return strs[s] = raw(s.c_str(), s.size() + 1);
    }

    struct Words {
        std::vector<u32> w;
        void u(u32 v) { w.push_back(v); }
        void f(float v) {
            u32 x;
            memcpy(&x, &v, 4);
            w.push_back(x);
        }
    };

    struct Char {
        u32 type = 0, data = 0;
        const SwfMovie *mv = nullptr;
        u16 id = 0;
        float sx = 0, sy = 0;  // largest placed scale, screen px per twip*20
    };
    std::vector<Char> chars{1};
    std::map<std::pair<const SwfMovie *, u16>, u32> index;
    std::vector<const SwfMovie *> movies;  // initialisation order: imported first

    void add_movie(const SwfMovie &mv) {
        if (std::find(movies.begin(), movies.end(), &mv) != movies.end()) return;
        for (auto &im : mv.imports) {
            if (lower(im.url) == "gfxfontlib.swf") continue;
            if (SwfMovie *m = ui.movie(im.url)) add_movie(*m);
            else fprintf(stderr, "osk-hud: import %s missing\n", im.url.c_str());
        }
        if (std::find(movies.begin(), movies.end(), &mv) == movies.end()) movies.push_back(&mv);
    }

    u32 char_of(const SwfMovie &mv, u16 id) {
        auto k = std::make_pair(&mv, id);
        auto it = index.find(k);
        if (it != index.end()) return it->second;
        const SwfMovie *o = nullptr;
        u16 real = 0;
        bool local = mv.shapes.count(id) || mv.sprites.count(id) || mv.edit_texts.count(id) || mv.texts.count(id);
        if (!local && ui.import_char(mv, id, &o, &real)) return index[k] = char_of(*o, real);
        if (!local && !mv.images.count(id)) return index[k] = 0;
        Char c;
        c.mv = &mv;
        c.id = id;
        c.type = mv.sprites.count(id) ? 2 : mv.edit_texts.count(id) ? 3 : 1;
        chars.push_back(c);
        u32 n = (u32)chars.size() - 1;
        index[k] = n;
        if (c.type == 2)
            for (auto &fr : mv.sprites.at(id).frames)
                for (auto &kv : fr) char_of(mv, kv.second.id);
        return n;
    }

    void walk(u32 ci, const SwfMatrix &m, int guard) {
        if (!ci || guard > 40) return;
        Char &c = chars[ci];
        float sx = std::hypot(m.a, m.b), sy = std::hypot(m.c, m.d);
        if (sx <= c.sx * 1.001f && sy <= c.sy * 1.001f) return;
        c.sx = std::max(c.sx, sx);
        c.sy = std::max(c.sy, sy);
        if (c.type != 2) return;
        const SwfMovie *mv = c.mv;
        std::set<std::string> seen;
        for (auto &fr : mv->sprites.at(c.id).frames)
            for (auto &kv : fr) {
                std::string key((const char *)&kv.second.m, sizeof(SwfMatrix));
                key += std::to_string(kv.second.id);
                if (seen.insert(key).second) walk(char_of(*mv, kv.second.id), m.mul(kv.second.m), guard + 1);
            }
    }

    // --- atlas ---------------------------------------------------------------------------------------------------
    struct Cell {
        Img img;       // RGBA8, with a 1 px border
        int x = 0, y = 0, page = 0;
        u32 patch = 0; // data offset of the part / glyph record to patch (u0 v0 u1 v1 at +0)
        u32 img_patch = 0;
        std::vector<u32> also;  // more records that show this cell (kanji shared by fonts)
        float x0 = 0, y0 = 0, x1 = 0, y1 = 0;  // used rectangle inside the cell, px
    };
    std::vector<Cell> art, glyph;

    static Img canvas_img(const SwfCanvas &cv) {
        Img o;
        o.w = cv.w;
        o.h = cv.h;
        o.px.resize((size_t)o.w * o.h * 4);
        for (size_t i = 0; i < (size_t)o.w * o.h; i++) {
            const float *p = &cv.px[i * 4];
            for (int c = 0; c < 3; c++) o.px[i * 4 + c] = (u8)std::min(255.f, p[3] > 0 ? p[c] / p[3] * 255.f + 0.5f : 0.f);
            o.px[i * 4 + 3] = (u8)std::min(255.f, p[3] * 255.f + 0.5f);
        }
        for (int pass = 0; pass < 2; pass++) {  // bleed colour into transparent texels
            std::vector<u8> src = o.px;
            for (int y = 0; y < o.h; y++)
                for (int x = 0; x < o.w; x++) {
                    u8 *d = &o.px[((size_t)y * o.w + x) * 4];
                    if (d[3] || d[0] || d[1] || d[2]) continue;
                    int r = 0, g = 0, b = 0, n = 0;
                    for (int dy = -1; dy <= 1; dy++)
                        for (int dx = -1; dx <= 1; dx++) {
                            int xx = x + dx, yy = y + dy;
                            if (xx < 0 || yy < 0 || xx >= o.w || yy >= o.h) continue;
                            const u8 *s = &src[((size_t)yy * o.w + xx) * 4];
                            if (!(s[3] || s[0] || s[1] || s[2])) continue;
                            r += s[0], g += s[1], b += s[2], n++;
                        }
                    if (n) d[0] = (u8)(r / n), d[1] = (u8)(g / n), d[2] = (u8)(b / n);
                }
        }
        return o;
    }
    Img raster(const Char &c, const SwfRect &b, float sx, float sy) {
        SwfMatrix m;
        m.a = sx / 20.f;
        m.d = sy / 20.f;
        m.tx = 1.f - b.xmin * m.a;
        m.ty = 1.f - b.ymin * m.d;
        SwfCanvas cv;
        cv.init((int)std::ceil((b.xmax - b.xmin) * m.a) + 2, (int)std::ceil((b.ymax - b.ymin) * m.d) + 2);
        SwfDrawOpts opt;
        opt.translate = &ui.translate;
        SwfCxform cx;
        swf_draw(cv, *c.mv, c.id, m, cx, ui, opt);
        return canvas_img(cv);
    }
    // Largest premultiplied difference between `a` and `b` stretched over it.
    static float diff(const Img &a, const Img &b) {
        float worst = 0;
        for (int y = 1; y < a.h - 1; y++)
            for (int x = 1; x < a.w - 1; x++) {
                float u = 1.f + (x - 1 + 0.5f) * (b.w - 2) / (a.w - 2) - 0.5f, v = 1.f + (y - 1 + 0.5f) * (b.h - 2) / (a.h - 2) - 0.5f;
                int ix = std::max(0, std::min(b.w - 2, (int)u)), iy = std::max(0, std::min(b.h - 2, (int)v));
                float fx = u - ix, fy = v - iy;
                auto s = [&](int c) {
                    auto t = [&](int xx, int yy) {
                        const u8 *p = &b.px[((size_t)yy * b.w + xx) * 4];
                        return c == 3 ? (float)p[3] : p[c] * p[3] / 255.f;
                    };
                    return (t(ix, iy) * (1 - fx) + t(ix + 1, iy) * fx) * (1 - fy) + (t(ix, iy + 1) * (1 - fx) + t(ix + 1, iy + 1) * fx) * fy;
                };
                const u8 *p = &a.px[((size_t)y * a.w + x) * 4];
                for (int c = 0; c < 4; c++) worst = std::max(worst, std::fabs(s(c) - (c == 3 ? (float)p[3] : p[c] * p[3] / 255.f)));
            }
        return worst;
    }

    u32 emit_shape(const Char &c) {
        SwfRect b{};
        Words w;
        const SwfMovie &mv = *c.mv;
        bool image = mv.images.count(c.id);
        const SwfBitmap *bm = image ? ui.bitmap(mv, c.id) : nullptr;
        if (image) {
            b.xmax = mv.images.at(c.id).width * 20.f;
            b.ymax = mv.images.at(c.id).height * 20.f;
        } else {
            swf_bounds(mv, c.id, 0, ui, b);
        }
        float bw = (b.xmax - b.xmin) / 20.f, bh = (b.ymax - b.ymin) / 20.f;
        w.f(b.xmin / 20.f), w.f(b.ymin / 20.f), w.f(b.xmax / 20.f), w.f(b.ymax / 20.f);
        if (bw <= 0.01f || bh <= 0.01f || (image && !bm)) {
            w.u(0);
            return raw(w.w.data(), w.w.size() * 4);
        }
        float sx = std::min(2.f, c.sx > 0 ? c.sx : 0.75f), sy = std::min(2.f, c.sy > 0 ? c.sy : 0.75f);
        sx = std::max(sx, 1.f / bw), sy = std::max(sy, 1.f / bh);
        if (bw * sx > 1000) sx = 1000 / bw;
        if (bh * sy > 1000) sy = 1000 / bh;
        Img im;
        if (image) {
            im.w = (int)bm->w + 2;
            im.h = (int)bm->h + 2;
            im.px.assign((size_t)im.w * im.h * 4, 0);
            for (u32 y = 0; y < bm->h; y++) memcpy(&im.px[((size_t)(y + 1) * im.w + 1) * 4], &bm->rgba[(size_t)y * bm->w * 4], bm->w * 4);
        } else {
            // whole pixels across the bounds, so the art stays sharp at its natural place
            sx = std::ceil(bw * sx - 0.01f) / bw, sy = std::ceil(bh * sy - 0.01f) / bh;
            im = raster(c, b, sx, sy);
        }
        bool solid = !image && im.w > 2 && im.h > 2;
        const u8 *mid = &im.px[((size_t)(im.h / 2) * im.w + im.w / 2) * 4];
        for (int y = 1; y < im.h - 1 && solid; y++)
            for (int x = 1; x < im.w - 1 && solid; x++)
                for (int k = 0; k < 4; k++)
                    if (std::abs(im.px[((size_t)y * im.w + x) * 4 + k] - mid[k]) > 3) solid = false;
        w.u(1);
        if (solid) {
            w.u(0xFFFFFFFFu);
            w.f(b.xmin / 20.f), w.f(b.ymin / 20.f), w.f(b.xmax / 20.f), w.f(b.ymax / 20.f);
            w.f(0), w.f(0), w.f(0), w.f(0);
            w.u((u32)mid[0] | (u32)mid[1] << 8 | (u32)mid[2] << 16 | (u32)mid[3] << 24);
            return raw(w.w.data(), w.w.size() * 4);
        }
        if (!image)  // gradients and large flat areas need far fewer texels
            for (int it = 0; it < 14; it++) {
                bool done = true;
                for (int ax = 0; ax < 2; ax++) {
                    if ((ax ? im.h : im.w) < 18) continue;
                    float nx = ax ? sx : sx * 0.5f, ny = ax ? sy * 0.5f : sy;
                    nx = std::ceil(bw * nx - 0.01f) / bw, ny = std::ceil(bh * ny - 0.01f) / bh;
                    Img h = raster(c, b, nx, ny);
                    if (diff(im, h) > 9.f) continue;
                    im = std::move(h);
                    sx = nx, sy = ny;
                    done = false;
                }
                if (done) break;
            }
        // edge texels repeated into the border of art that fills its bounds, so stretching it shows no seam
        for (int y = 1; y < im.h - 1; y++)
            for (int side = 0; side < 2; side++) {
                const u8 *s = &im.px[((size_t)y * im.w + (side ? im.w - 2 : 1)) * 4];
                u8 *d = &im.px[((size_t)y * im.w + (side ? im.w - 1 : 0)) * 4];
                if (!d[3]) memcpy(d, s, 4);
            }
        for (int x = 0; x < im.w; x++)
            for (int side = 0; side < 2; side++) {
                const u8 *s = &im.px[((size_t)(side ? im.h - 2 : 1) * im.w + x) * 4];
                u8 *d = &im.px[((size_t)(side ? im.h - 1 : 0) * im.w + x) * 4];
                if (!d[3]) memcpy(d, s, 4);
            }
        Cell cell;
        cell.x0 = 1, cell.y0 = 1;
        cell.x1 = 1 + (image ? (float)bm->w : bw * sx), cell.y1 = 1 + (image ? (float)bm->h : bh * sy);
        cell.img = std::move(im);
        w.u(0);
        w.f(b.xmin / 20.f), w.f(b.ymin / 20.f), w.f(b.xmax / 20.f), w.f(b.ymax / 20.f);
        w.f(0), w.f(0), w.f(0), w.f(0), w.u(0xFFFFFFFFu);
        u32 o = raw(w.w.data(), w.w.size() * 4);
        cell.img_patch = o + 5 * 4;
        cell.patch = o + 10 * 4;
        art.push_back(std::move(cell));
        return o;
    }

    u32 emit_sprite(u32 ci) {
        const SwfMovie &mv = *chars[ci].mv;
        u16 id = chars[ci].id;
        const SwfSprite &sp = mv.sprites.at(id);
        return emit_timeline(mv, sp, id);
    }
    u32 emit_timeline(const SwfMovie &mv, const SwfSprite &sp, u16 id) {
        Words w, fr, lb;
        for (size_t f = 0; f < sp.frames.size(); f++) {
            std::vector<u32> pl, ac;
            for (auto &kv : sp.frames[f]) {
                const SwfPlace &p = kv.second;
                u32 ci = char_of(mv, p.id);
                if (!ci) continue;
                Words r;
                r.u(p.depth), r.u(ci), r.u(p.clip_depth), r.u(p.name.empty() ? 0 : str(p.name)), r.u(p.visible ? 1 : 0);
                r.f(p.m.a), r.f(p.m.b), r.f(p.m.c), r.f(p.m.d), r.f(p.m.tx / 20.f), r.f(p.m.ty / 20.f);
                for (int k = 0; k < 4; k++) r.f(p.cx.mul[k]);
                for (int k = 0; k < 4; k++) r.f(p.cx.add[k] / 255.f);
                r.u(p.construct.empty() ? 0 : rec(p.construct.data(), p.construct.size())), r.u((u32)p.construct.size()), r.u(p.blend);
                r.u(p.shadow), r.f(p.shadow_x), r.f(p.shadow_y), r.f(p.shadow_blur), r.f(p.shadow_strength);
                if (p.blend > 1) printf("  clip %s in %u: blend %u\n", p.name.c_str(), id, p.blend);
                pl.push_back(rec(r.w.data(), r.w.size() * 4));
            }
            for (auto &a : mv.actions)
                if (!a.init && a.sprite == id && a.frame == f) {
                    ac.push_back(raw(a.bytes.data(), a.bytes.size()));
                    ac.push_back((u32)a.bytes.size());
                }
            fr.u((u32)pl.size());
            fr.u(pl.empty() ? 0 : rec(pl.data(), pl.size() * 4));
            fr.u((u32)ac.size() / 2);
            fr.u(ac.empty() ? 0 : raw(ac.data(), ac.size() * 4));
        }
        for (auto &l : sp.labels) lb.u(str(l.first)), lb.u(l.second);
        w.u((u32)sp.frames.size());
        w.u(rec(fr.w.data(), fr.w.size() * 4));
        w.u((u32)sp.labels.size());
        w.u(lb.w.empty() ? 0 : raw(lb.w.data(), lb.w.size() * 4));
        auto grid = mv.grids.find(id);
        w.u(grid != mv.grids.end() && &sp != &mv.root ? 1 : 0);
        if (w.w.back()) w.f(grid->second.xmin / 20.f), w.f(grid->second.ymin / 20.f), w.f(grid->second.xmax / 20.f), w.f(grid->second.ymax / 20.f);
        return raw(w.w.data(), w.w.size() * 4);
    }

    // --- text ----------------------------------------------------------------------------------------------------
    std::vector<std::string> fonts;
    std::vector<std::set<int>> font_sizes;
    u32 font_index(const std::string &sym) {
        for (u32 i = 0; i < fonts.size(); i++)
            if (fonts[i] == sym) return i;
        const SwfMovie *o;
        if (!ui.font_symbol(sym, &o)) {
            fprintf(stderr, "osk-hud: font %s not found\n", sym.c_str());
            return 0;
        }
        fonts.push_back(sym);
        font_sizes.emplace_back();
        return (u32)fonts.size() - 1;
    }
    u32 text_font(const SwfMovie &mv, const SwfEditText &t) {
        for (auto &im : mv.imports)
            if (im.id == t.font) return font_index(im.name);
        auto it = mv.fonts.find(t.font);
        if (it != mv.fonts.end()) return font_index(it->second.name);
        if (!t.font_class.empty()) return font_index(t.font_class);
        return font_index("$EverywhereMediumFont");
    }
    u32 emit_text(const Char &c) {
        const SwfEditText &t = c.mv->edit_texts.at(c.id);
        u32 f = text_font(*c.mv, t);
        std::vector<std::string> faces;
        for (size_t p = 0; (p = t.text.find("face=\"", p)) != std::string::npos; p += 6) {
            std::string n = t.text.substr(p + 6, t.text.find('"', p + 6) - p - 6);
            u32 fi = font_index(n);
            font_sizes[fi].insert((int)std::lround(t.height / 20.f * (c.sy > 0 ? c.sy : 0.75f)));
        }
        font_sizes[f].insert((int)std::lround(t.height / 20.f * (c.sy > 0 ? c.sy : 0.75f)));
        Words w;
        w.f(t.bounds.xmin / 20.f), w.f(t.bounds.ymin / 20.f), w.f(t.bounds.xmax / 20.f), w.f(t.bounds.ymax / 20.f);
        w.u(f), w.f(t.height / 20.f), w.u(t.rgba), w.u(t.align);
        w.f(t.left_margin / 20.f), w.f(t.right_margin / 20.f), w.f(t.indent / 20.f), w.f(t.leading / 20.f);
        w.u((t.html ? 1u : 0u) | (t.multiline ? 2u : 0u) | (t.word_wrap ? 4u : 0u));
        w.u(t.var.empty() ? 0 : str(t.var));
        w.u(t.text.empty() ? 0 : str(t.text));
        w.f(t.letter_spacing);
        return raw(w.w.data(), w.w.size() * 4);
    }
    u32 emit_fonts() {
        Words w;
        std::map<std::pair<const SwfGlyph *, u32>, size_t> wide_cells;  // kanji: one size, shared by the fonts that map to one
        for (size_t i = 0; i < fonts.size(); i++) {
            std::vector<int> sz;
            for (int s : font_sizes[i])
                if (s >= 6) sz.push_back(std::min(s, 64));
            if (sz.empty()) sz.push_back(18);
            std::vector<int> keep;  // sizes within 12 % share the larger one's glyphs
            for (int k = (int)sz.size() - 1; k >= 0; k--)
                if (keep.empty() || keep.back() > sz[k] * 1.12f) keep.push_back(sz[k]);
            while (keep.size() > 5) {
                size_t best = 1;
                for (size_t k = 1; k < keep.size(); k++)
                    if ((float)keep[k - 1] / keep[k] < (float)keep[best - 1] / keep[best]) best = k;
                keep.erase(keep.begin() + (long)best);
            }
            std::sort(keep.begin(), keep.end());
            // The engine takes a kanji from whichever size has it: one of 20 px, where the font has any.
            const SwfMovie *owner = nullptr;
            const SwfFont *sf = ui.font_symbol(fonts[i], &owner);
            std::map<u32, const SwfGlyph *> kanji;
            if (sf && !ui.chars.empty() && osk::text::is_wide(*ui.chars.rbegin()))
                for (const FontGlyph &g : font_glyphs(ui, *sf, true))
                    if (osk::text::is_wide(g.code)) kanji[g.code] = g.g;
            const bool wide = !kanji.empty();
            if (wide && std::find(keep.begin(), keep.end(), 20) == keep.end()) keep.push_back(20), std::sort(keep.begin(), keep.end());
            Words sw;
            for (int px : keep) {
                BakedFont bf;
                if (!bake_font(ui, fonts[i], (float)px, bf, false, wide && px == 20)) continue;
                Words g;
                std::vector<std::pair<size_t, size_t>> cells;
                u32 n = 0;
                for (size_t k = 0; k < bf.glyphs.size(); k++) {
                    const OskHudGlyph &og = bf.glyphs[k];
                    bool want = (og.code >= 32 && og.code <= 0xFF) || (og.code >= 0x2010 && og.code <= 0x2026) || ui.chars.count(og.code);
                    if (!want) continue;
                    g.u(og.code), g.f(og.advance_q4 / 16.f);
                    g.f((float)og.x_off), g.f((float)og.y_off), g.f((float)og.w), g.f((float)og.h);
                    cells.push_back({g.w.size() * 4, k});
                    g.f(0), g.f(0), g.f(0), g.f(0), g.u(0);
                    n++;
                }
                u32 go = raw(g.w.data(), g.w.size() * 4);
                for (auto &cp : cells) {
                    if (!bf.glyphs[cp.second].w) continue;
                    if (osk::text::is_wide(bf.glyphs[cp.second].code)) {
                        const u32 code = bf.glyphs[cp.second].code;
                        auto at = wide_cells.emplace(std::make_pair(kanji.at(code), code), glyph.size());
                        if (!at.second) {
                            glyph[at.first->second].also.push_back(go + (u32)cp.first);
                            continue;
                        }
                    }
                    Cell c;
                    c.img = bf.bitmaps[cp.second];
                    c.patch = go + (u32)cp.first;
                    c.img_patch = c.patch + 16;
                    c.x1 = (float)c.img.w, c.y1 = (float)c.img.h;
                    glyph.push_back(std::move(c));
                }
                sw.f((float)px), sw.f(bf.ascent), sw.f(bf.descent), sw.f(bf.line - bf.ascent - bf.descent), sw.u(n), sw.u(go);
            }
            w.u(str(fonts[i])), w.u((u32)sw.w.size() / 6), w.u(raw(sw.w.data(), sw.w.size() * 4));
            printf("  font %-24s", fonts[i].c_str());
            for (int px : keep) printf(" %d", px);
            printf("\n");
        }
        return raw(w.w.data(), w.w.size() * 4);
    }

    void patch(u32 o, const void *p, size_t n) { memcpy(&blob[o - kHeader], p, n); }

    std::vector<std::vector<u8>> pages;  // last in the file, so a player can let go of them once uploaded
    // RGBA8 page -> swizzled BC3. A block's colours come from its visible texels only.
    static std::vector<u8> bc3_page(const std::vector<u8> &px, int W, int H) {
        const int bw = W / 4, bh = H / 4;
        std::vector<u8> lin((size_t)bw * bh * 16), out(lin.size());
        for (int by = 0; by < bh; by++)
            for (int bx = 0; bx < bw; bx++) {
                u8 t[16][4], *d = &lin[((size_t)by * bw + bx) * 16];
                int seen = -1, lo = 255, hi = 0;
                for (int i = 0; i < 16; i++) {
                    memcpy(t[i], &px[((size_t)(by * 4 + i / 4) * W + bx * 4 + i % 4) * 4], 4);
                    if (t[i][3] && (seen < 0 || t[i][3] > t[seen][3])) seen = i;
                    lo = std::min<int>(lo, t[i][3]), hi = std::max<int>(hi, t[i][3]);
                }
                if (seen < 0) continue;
                for (int i = 0; i < 16; i++)
                    if (!t[i][3]) memcpy(t[i], t[seen], 3);
                d[0] = (u8)hi, d[1] = (u8)lo;
                u64 bits = 0;
                if (hi > lo)
                    for (int i = 0; i < 16; i++) {
                        int k = ((hi - t[i][3]) * 14 + (hi - lo)) / (2 * (hi - lo));  // 0 = hi .. 7 = lo
                        bits |= (u64)(k == 0 ? 0 : k == 7 ? 1 : k + 1) << (3 * i);
                    }
                for (int k = 0; k < 6; k++) d[2 + k] = (u8)(bits >> (8 * k));
                oska::bc1_encode_block(t, d + 8);
            }
        oska::gxm_swizzle(lin.data(), out.data(), 16, (u32)bw, (u32)bh);
        return out;
    }

    // Packs cells into pages of W texels, at most 1024 rows; writes the pages and patches the users' uv.
    void pack(std::vector<Cell> &cells, int W, int bpp, Words &imgs, u32 first_page) {
        std::vector<size_t> ord(cells.size());
        for (size_t i = 0; i < ord.size(); i++) ord[i] = i;
        std::sort(ord.begin(), ord.end(), [&](size_t a, size_t b) { return cells[a].img.h > cells[b].img.h; });
        std::vector<int> heights;
        Packer pk(W);
        int page = 0;
        for (size_t i : ord) {
            Cell &c = cells[i];
            // art cells start on 4x4 blocks: the pages are BC3
            int cw = std::min(c.img.w, W), ch = c.img.h;
            if (bpp == 4) cw = (cw + 3) & ~3, ch = (ch + 3) & ~3;
            if (!pk.place(cw, ch, c.x, c.y)) continue;
            if (c.y + ch > 1024) {
                heights.push_back(pk.y);
                pk = Packer(W);
                pk.place(cw, ch, c.x, c.y);
                page++;
            }
            c.page = page;
        }
        if (!cells.empty()) heights.push_back(pk.height());
        for (size_t pg = 0; pg < heights.size(); pg++) {
            int H = (heights[pg] + 7) & ~7;
            if (bpp == 4)
                for (int h2 = 8; (H = h2) < heights[pg];) h2 *= 2;
            std::vector<u8> px((size_t)W * H * bpp);
            for (auto &c : cells) {
                if (c.page != (int)pg) continue;
                for (int y = 0; y < c.img.h; y++)
                    memcpy(&px[((size_t)(c.y + y) * W + c.x) * bpp], &c.img.px[(size_t)y * c.img.w * bpp], (size_t)std::min(c.img.w, W) * bpp);
                float uv[4] = {(c.x + c.x0) / W, (c.y + c.y0) / H, (c.x + c.x1) / W, (c.y + c.y1) / H};
                patch(c.patch, uv, 16);
                u32 idx = bpp == 1 ? (u32)pg : first_page + (u32)pg;  // glyph pages count from the first one
                if (c.img_patch) patch(c.img_patch, &idx, 4);
                for (u32 o : c.also) patch(o, uv, 16), patch(o + 16, &idx, 4);
            }
            if (bpp == 4) px = bc3_page(px, W, H);
            imgs.u((u32)W), imgs.u((u32)H), imgs.u(bpp == 1 ? 1 : 2), imgs.u(0);
            pages.push_back(std::move(px));
            printf("  %s page %dx%d\n", bpp == 1 ? "glyph" : "art", W, H);
        }
    }

    int write(const char *movie, const char *out) {
        SwfMovie *mv = ui.movie(movie);
        if (!mv) {
            fprintf(stderr, "osk-hud: cannot read %s\n", movie);
            return 1;
        }
        add_movie(*mv);
        chars.push_back({});  // the root timeline
        u32 root = 1;
        chars[root].mv = mv;
        chars[root].type = 2;
        for (const SwfMovie *m : movies) {
            for (auto &e : m->exports) char_of(*m, e.second);
            for (auto &a : m->actions)
                if (!a.init) char_of(*m, a.sprite);
            std::string t;
            for (auto &kv : m->tag_counts)
                if (kv.first == 34 || kv.first == 46 || kv.first == 84 || kv.first == 78 || kv.first == 7) t += " tag" + std::to_string(kv.first) + "x" + std::to_string(kv.second);
            if (!t.empty()) printf("  %s:%s\n", ui.movie_path(*m).c_str(), t.c_str());
        }
        for (auto &fr : mv->root.frames)
            for (auto &kv : fr) char_of(*mv, kv.second.id);
        SwfMatrix scr;
        scr.a = scr.d = 0.75f;
        for (auto &fr : mv->root.frames)
            for (auto &kv : fr) walk(char_of(*mv, kv.second.id), scr.mul(kv.second.m), 0);
        for (const SwfMovie *m : movies)
            for (auto &e : m->exports) walk(char_of(*m, e.second), scr, 0);
        font_index("$EverywhereMediumFont");
        font_index("$EverywhereBoldFont");
        chars[root].data = emit_timeline(*mv, mv->root, 0);
        for (u32 i = 2; i < chars.size(); i++) {
            Char &c = chars[i];
            c.data = c.type == 1 ? emit_shape(c) : c.type == 2 ? emit_sprite(i) : emit_text(c);
        }
        Words cw, ex, in, im, tr;
        for (auto &c : chars) cw.u(c.type), cw.u(c.data);
        for (const SwfMovie *m : movies)
            for (auto &e : m->exports)
                if (u32 ci = char_of(*m, e.second)) ex.u(str(e.first)), ex.u(ci);
        for (const SwfMovie *m : movies)
            for (auto &a : m->actions)
                if (a.init) in.u(raw(a.bytes.data(), a.bytes.size())), in.u((u32)a.bytes.size());
        u32 fo = emit_fonts();
        pack(art, 1024, 4, im, 0);
        u32 npages = (u32)im.w.size() / 4;
        pack(glyph, 512, 1, im, npages);
        for (auto &kv : ui.translate) {
            tr.u(str(kv.first)), tr.u(str(kv.second));
        }
        Words h;
        h.u(0x4657534Fu), h.u(3);
        h.f((mv->stage.xmax - mv->stage.xmin) / 20.f), h.f((mv->stage.ymax - mv->stage.ymin) / 20.f), h.f(mv->fps);
        h.u((u32)chars.size()), h.u(raw(cw.w.data(), cw.w.size() * 4));
        h.u((u32)ex.w.size() / 2), h.u(raw(ex.w.data(), ex.w.size() * 4));
        h.u((u32)in.w.size() / 2), h.u(raw(in.w.data(), in.w.size() * 4));
        h.u((u32)fonts.size()), h.u(fo);
        u32 imo = raw(im.w.data(), im.w.size() * 4);
        h.u((u32)im.w.size() / 4), h.u(imo);
        h.u((u32)tr.w.size() / 2), h.u(raw(tr.w.data(), tr.w.size() * 4));
        while (blob.size() & 15) blob.push_back(0);
        u32 code = (u32)blob.size() + kHeader;
        for (size_t i = 0; i < pages.size(); i++) {
            u32 o = raw(pages[i].data(), pages[i].size());
            patch(imo + (u32)i * 16 + 12, &o, 4);
        }
        h.u(root), h.u(npages), h.u((u32)blob.size() + kHeader), h.u(code);
        h.w.resize(kHeader / 4);
        FILE *f = fopen(out, "wb");
        if (!f) {
            perror(out);
            return 1;
        }
        fwrite(h.w.data(), 1, kHeader, f);
        fwrite(blob.data(), 1, blob.size(), f);
        fclose(f);
        printf("%s: %zu chars, %zu inits, %.2f MB\n", out, chars.size(), in.w.size() / 2, (blob.size() + kHeader) / 1048576.0);
        return 0;
    }
};

// more: "$Font=18,34": a font its texts may ask for, as big as they are shown
int cmd_swf(Interface &ui, const char *movie, const char *out, int nmore, char **more) {
    SwfPak p(ui);
    for (int i = 0; i < nmore; i++) {
        std::string a = more[i];
        const size_t eq = a.find('=');
        std::set<int> &sizes = p.font_sizes[(p.font_index("$EverywhereMediumFont"), p.font_index(a.substr(0, eq)))];
        for (size_t at = eq; at != std::string::npos; at = a.find(',', at + 1)) sizes.insert(std::atoi(a.c_str() + at + 1));
    }
    return p.write(movie, out);
}
