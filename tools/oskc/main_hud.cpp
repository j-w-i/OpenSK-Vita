// osk-hud: Skyrim interface movies (Scaleform GFX/SWF) -> baked HUD atlases + layout (T-HUD).
//   osk-hud info   <data-dir> <movie>                          tags, exports, named instances
//   osk-hud render <data-dir> <movie> <char> <out.png> [--scale s] [--frame n] [--bg rrggbb]
//                  [--text inst=value]... [--child inst=frame]... [--hide inst]...
//       <char> = export name, numeric id or "root"; renders the character with its bounds at `scale` px per
//       stage pixel (default 0.75 = 1280x720 stage -> 960x544 Vita screen) for visual checks.
// The movies come from "Skyrim - Interface.bsa" (+ loose files under Data/Interface, which win).
// Fonts imported from gfxfontlib.swf resolve through interface/fontconfig.txt to the fonts in the fontlib movies.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include <osk/utf8.h>

#include "bc_codec.h"
#include "bsa.h"
#include "oskview/png_io.h"
#include "strings_table.h"
#include "swf.h"
#include "system_font.h"
#include "util.h"
#include "texture.h"

#include <osk/hud.h>
#include <osk/bookpics.h>
#include <osk/hash.h>
#include <osk/letters.h>

#include <algorithm>
#include <cmath>

using namespace oska;

namespace {

std::string lower(std::string s) {
    for (auto &c : s) c = (char)tolower((unsigned char)c);
    for (auto &c : s)
        if (c == '\\') c = '/';
    return s;
}

struct Interface : SwfResolver {
    std::string data_dir;
    BsaSet bsa;
    std::map<std::string, std::unique_ptr<SwfMovie>> movies;  // lower path -> movie
    std::map<std::string, SwfBitmap> bitmaps;                 // lower path -> image
    std::vector<std::string> fontlibs;                        // movie paths
    std::map<std::string, std::pair<std::string, bool>> font_map;  // "$EverywhereFont" -> (name, bold)
    std::map<std::string, std::string> translate;              // "$LEVEL" -> "LEVEL" (Translate_<LANG>.txt)
    std::string lang = "English";
    std::set<u32> letters;  // beyond ASCII, in a language other than English
    std::set<u32> shared;   // of those: the ones all fonts share (letters.osk), when there are thousands

    bool read_file(const std::string &rel, std::vector<u8> &out) {
        std::string l = lower(rel);
        if (oska::read_file_nocase(data_dir, l, out)) return true;
        return bsa.extract(l, out, nullptr);
    }

    bool open(const std::string &dir) {
        data_dir = dir;
        std::string err;
        if (!bsa.open_data_dir(dir, {"Interface"}, &err)) {
            fprintf(stderr, "osk-hud: %s\n", err.c_str());
            return false;
        }
        std::vector<u8> tr;
        if (read_file("interface/translate_" + lower(lang) + ".txt", tr) || read_file("interface/translate_english.txt", tr)) osk::esm::read_words(tr, translate);
        {  // the letters its texts are written with (English: the fonts' Latin ones; or a translation sits in the English files)
            osk::esm::StringTables st;
            for (const char *p : {"Skyrim.esm", "Update.esm", "Dawnguard.esm", "HearthFires.esm", "Dragonborn.esm", "ccQDRSSE001-SurvivalMode.esl"}) st.load_for_plugin(dir, p, lang);
            auto add = [&](const std::string &t) {
                for (const char *s = t.c_str(); *s;) {
                    const u32 c = osk_utf8_next(&s);
                    if (c > 0x7E) letters.insert(c), letters.insert(osk_letter_upper(c));
                }
            };
            st.each(add);
            for (auto &w : translate) add(w.second);
            const bool thousands = std::any_of(letters.begin(), letters.end(), osk_letter_wide);
            if (lower(lang) == "english" && !thousands) letters.clear();
            if (thousands)  // 　、。《》「」！（），：；？ and the full-width digits, which names and counts are put together with
                for (u32 c : {0x3000, 0x3001, 0x3002, 0x300A, 0x300B, 0x300C, 0x300D, 0xFF01, 0xFF08, 0xFF09, 0xFF0C, 0xFF1A, 0xFF1B, 0xFF1F}) letters.insert(c);
        }
        std::vector<u8> cfg;
        if (read_file(font_config(), cfg)) {
            std::istringstream in(std::string(cfg.begin(), cfg.end()));
            std::string line;
            while (std::getline(in, line)) {
                auto q = [&](size_t from, size_t &a, size_t &b) {
                    a = line.find('"', from);
                    b = a == std::string::npos ? a : line.find('"', a + 1);
                    return b != std::string::npos;
                };
                size_t a, b;
                if (line.rfind("fontlib", 0) == 0 && q(0, a, b)) fontlibs.push_back(lower(line.substr(a + 1, b - a - 1)));
                if (line.rfind("map", 0) == 0 && q(0, a, b)) {
                    std::string key = line.substr(a + 1, b - a - 1);
                    size_t c, d;
                    if (q(b + 1, c, d)) {
                        std::string name = line.substr(c + 1, d - c - 1);
                        bool bold = line.find("Bold", d) != std::string::npos;
                        font_map[key] = {name, bold};
                    }
                }
            }
        }
        if (std::any_of(letters.begin(), letters.end(), osk_letter_wide)) {
            const SwfMovie *o = nullptr;
            const SwfFont *f = font_symbol("$EverywhereMediumFont", &o);
            std::set<u32> has;
            if (f)
                for (auto &g : f->glyphs) has.insert(g.code);
            for (u32 c : letters)
                if (osk_letter_wide(c) || !has.count(c)) shared.insert(c);
        }
        return true;
    }

    // Fonts/sFontConfigFile of the game's settings: some languages' installs name another file there.
    std::string font_config() {
        for (const char *ini : {"/../Skyrim_default.ini", "/../Skyrim.ini", "/Skyrim.ini"}) {
            std::ifstream in(data_dir + ini);
            for (std::string line; std::getline(in, line);) {
                std::string l = lower(line);
                l.erase(std::remove_if(l.begin(), l.end(), [](unsigned char c) { return c <= ' '; }), l.end());
                std::vector<u8> t;
                if (l.rfind("sfontconfigfile=", 0) == 0 && read_file(l.substr(16), t)) return l.substr(16);
            }
        }
        return "interface/fontconfig.txt";
    }
    // Every font file there is: loose ones first.
    std::vector<std::string> font_files() {
        std::vector<std::string> o;
        std::error_code ec;
        for (auto &e : std::filesystem::directory_iterator(data_dir, ec)) {
            if (!e.is_directory(ec) || lower(e.path().filename().string()) != "interface") continue;
            for (auto &f : std::filesystem::directory_iterator(e.path(), ec)) o.push_back("interface/" + lower(f.path().filename().string()));
        }
        for (auto &p : bsa.list("interface/")) o.push_back(p);
        o.erase(std::remove_if(o.begin(), o.end(), [](const std::string &p) {
            return p.rfind("interface/font", 0) != 0 || p.size() < 4 || (p.substr(p.size() - 4) != ".swf" && p.substr(p.size() - 4) != ".gfx"); }), o.end());
        return o;
    }

    SwfMovie *movie(const std::string &path) {
        std::string l = lower(path);
        if (l.rfind("interface/", 0) != 0) l = "interface/" + l;
        auto it = movies.find(l);
        if (it != movies.end()) return it->second.get();
        std::vector<u8> d;
        std::unique_ptr<SwfMovie> mv;
        if (read_file(l, d)) {
            mv.reset(new SwfMovie);
            std::string err;
            if (!swf_parse(d.data(), d.size(), *mv, err)) {
                fprintf(stderr, "osk-hud: %s: %s\n", l.c_str(), err.c_str());
                mv.reset();
            }
        }
        SwfMovie *p = mv.get();
        movies[l] = std::move(mv);
        return p;
    }

    std::string movie_path(const SwfMovie &mv) const {
        for (auto &kv : movies)
            if (kv.second.get() == &mv) return kv.first;
        return "";
    }

    const SwfBitmap *bitmap(const SwfMovie &mv, u16 id) override {
        auto it = mv.images.find(id);
        if (it == mv.images.end()) return nullptr;
        std::string dir = movie_path(mv);
        dir = dir.substr(0, dir.rfind('/') + 1);
        std::string path = lower(dir + it->second.file);
        auto b = bitmaps.find(path);
        if (b != bitmaps.end()) return b->second.w ? &b->second : nullptr;
        SwfBitmap bm;
        std::vector<u8> d;
        std::string err;
        if (!read_file(path, d) || !swf_decode_dds(d.data(), d.size(), bm, err)) {
            fprintf(stderr, "osk-hud: image %s: %s\n", path.c_str(), err.empty() ? "missing" : err.c_str());
            bm = SwfBitmap();
        }
        auto &slot = bitmaps[path] = std::move(bm);
        return slot.w ? &slot : nullptr;
    }

    const SwfFont *font_by_name(const std::string &name, bool bold, const SwfMovie **owner) {
        const SwfFont *fallback = nullptr;
        const SwfMovie *fo = nullptr;
        for (auto &lib : fontlibs) {
            SwfMovie *m = movie(lib);
            if (!m) continue;
            for (auto &kv : m->fonts) {
                if (kv.second.name != name || kv.second.glyphs.empty()) continue;
                if (kv.second.bold == bold) {
                    *owner = m;
                    return &kv.second;
                }
                if (!fallback) {
                    fallback = &kv.second;
                    fo = m;
                }
            }
        }
        *owner = fo;
        return fallback;
    }

    const SwfFont *font_symbol(const std::string &sym, const SwfMovie **owner) {
        auto it = font_map.find(sym);
        if (it != font_map.end()) return font_by_name(it->second.first, it->second.second, owner);
        return font_by_name(sym, false, owner);
    }

    const SwfFont *font(const SwfMovie &mv, u16 id, const SwfMovie **owner) override {
        auto it = mv.fonts.find(id);
        if (it != mv.fonts.end() && !it->second.glyphs.empty()) {
            *owner = &mv;
            return &it->second;
        }
        if (it != mv.fonts.end()) {  // empty device font: by name
            const SwfFont *f = font_symbol(it->second.name, owner);
            if (f) return f;
        }
        for (auto &im : mv.imports)
            if (im.id == id) return font_symbol(im.name, owner);
        return nullptr;
    }

    bool import_char(const SwfMovie &mv, u16 id, const SwfMovie **owner, u16 *real) override {
        for (auto &im : mv.imports) {
            if (im.id != id) continue;
            std::string url = lower(im.url);
            if (url == "gfxfontlib.swf") return false;
            SwfMovie *m = movie(url);
            if (!m) return false;
            auto e = m->exports.find(im.name);
            if (e == m->exports.end()) return false;
            *owner = m;
            *real = e->second;
            return true;
        }
        return false;
    }
};

#include "swf_actions.inc"

void named_instances(const SwfMovie &mv, const SwfSprite &sp, const std::string &prefix, int depth) {
    if (depth > 12 || sp.frames.empty()) return;
    for (auto &kv : sp.frames[0]) {
        const SwfPlace &p = kv.second;
        std::string exp;
        for (auto &e : mv.exports)
            if (e.second == p.id) exp = e.first;
        std::string path = prefix + (p.name.empty() ? "#" + std::to_string(p.depth) : p.name);
        const char *kind = mv.shapes.count(p.id) ? "shape" : mv.sprites.count(p.id) ? "sprite"
                           : mv.edit_texts.count(p.id) ? "edittext" : mv.texts.count(p.id) ? "text" : "?";
        if (!p.name.empty() || mv.sprites.count(p.id))
            printf("%-70s id %-4u %-8s frames %-3zu at (%.1f, %.1f)%s%s%s\n", path.c_str(), p.id, kind,
                   mv.sprites.count(p.id) ? mv.sprites.at(p.id).frames.size() : (size_t)1, p.m.tx / 20, p.m.ty / 20,
                   exp.empty() ? "" : " export ", exp.c_str(), p.clip_depth ? " [mask]" : "");
        if (mv.edit_texts.count(p.id)) {
            auto &t = mv.edit_texts.at(p.id);
            printf("%-70s   font %u '%s' h %.1f px color %08x align %u text \"%s\"\n", "", t.font, t.font_class.c_str(),
                   t.height / 20, t.rgba, t.align, t.text.substr(0, 60).c_str());
        }
        auto s = mv.sprites.find(p.id);
        if (s != mv.sprites.end()) named_instances(mv, s->second, path + ".", depth + 1);
    }
}

int cmd_info(Interface &ui, const char *movie) {
    SwfMovie *mv = ui.movie(movie);
    if (!mv) return 1;
    printf("version %u stage %.0fx%.0f fps %.1f shapes %zu sprites %zu fonts %zu edittexts %zu texts %zu images %zu "
           "unknown tags %u\n",
           mv->version, (mv->stage.xmax - mv->stage.xmin) / 20, (mv->stage.ymax - mv->stage.ymin) / 20, mv->fps,
           mv->shapes.size(), mv->sprites.size(), mv->fonts.size(), mv->edit_texts.size(), mv->texts.size(),
           mv->images.size(), mv->unknown_tags);
    for (auto &f : mv->fonts)
        printf("font %u '%s' ('%s')%s%s glyphs %zu ascent %.0f descent %.0f kerning pairs %zu\n", f.first, f.second.name.c_str(),
               f.second.full_name.c_str(), f.second.bold ? " bold" : "", f.second.font3 ? " (font3)" : "", f.second.glyphs.size(),
               f.second.ascent, f.second.descent, f.second.kerning.size());
    for (auto &e : mv->exports)
        if (!mv->images.count(e.second)) printf("export %u '%s'\n", e.second, e.first.c_str());
    for (auto &im : mv->imports) printf("import %u '%s' from %s\n", im.id, im.name.c_str(), im.url.c_str());
    for (auto &sp : mv->sprites)
        for (auto &l : sp.second.labels) printf("label sprite %u frame %u '%s'\n", sp.first, l.second, l.first.c_str());
    named_instances(*mv, mv->root, "", 0);
    return 0;
}

bool find_instance(const SwfMovie &mv, const std::string &path, SwfMatrix &world, u16 &id,
                   const std::map<std::string, u32> &frames);

// T-HUD2: per-frame display list of a sprite (export name, numeric id or instance path "A.B.C" from the root):
// depth, id, name, position (stage px), scale, colour-transform alpha (mul / add) and the frame's label. For reading
// the authored fade / flash / slide timings out of the movie.
int cmd_timeline(Interface &ui, const char *movie, const char *what) {
    SwfMovie *mv = ui.movie(movie);
    if (!mv) return 1;
    u16 id = 0;
    std::string w = what;
    auto e = mv->exports.find(w);
    if (e != mv->exports.end()) id = e->second;
    else if (w.find_first_not_of("0123456789") == std::string::npos) id = (u16)atoi(what);
    else {
        SwfMatrix m;
        if (!find_instance(*mv, w, m, id, {})) {
            fprintf(stderr, "osk-hud: %s not found\n", what);
            return 1;
        }
    }
    auto s = mv->sprites.find(id);
    if (s == mv->sprites.end()) {
        fprintf(stderr, "osk-hud: %u is not a sprite\n", id);
        return 1;
    }
    std::map<u32, std::string> lab;
    for (auto &l : s->second.labels) lab[l.second] = l.first;
    printf("sprite %u: %zu frames\n", id, s->second.frames.size());
    std::string prev;
    for (size_t f = 0; f < s->second.frames.size(); f++) {
        std::string line;
        char buf[256];
        for (auto &kv : s->second.frames[f]) {
            const SwfPlace &p = kv.second;
            snprintf(buf, sizeof buf, " [d%u id%u%s%s (%.1f,%.1f) s%.2f,%.2f a%.2f%+.0f]", p.depth, p.id,
                     p.name.empty() ? "" : " ", p.name.c_str(), p.m.tx / 20, p.m.ty / 20, std::sqrt(p.m.a * p.m.a + p.m.b * p.m.b),
                     std::sqrt(p.m.c * p.m.c + p.m.d * p.m.d), p.cx.mul[3], p.cx.add[3]);
            line += buf;
            for (u8 k : p.filters) {  // filters: f<kind>; a drop shadow with its colour, offset, blur and strength
                if (k == 0 && p.shadow) snprintf(buf, sizeof buf, " f0(%08x %+.1f,%+.1f b%.1f s%.2f)", p.shadow, p.shadow_x, p.shadow_y,
                                                 p.shadow_blur, p.shadow_strength);
                else snprintf(buf, sizeof buf, " f%u", k);
                line += buf;
            }
        }
        auto l = lab.find((u32)f);
        if (line != prev || l != lab.end())
            printf("%4zu%s%s:%s\n", f, l != lab.end() ? " @" : "", l != lab.end() ? l->second.c_str() : "", line.c_str());
        prev = line;
    }
    return 0;
}

int cmd_render(Interface &ui, int argc, char **argv) {
    if (argc < 4) return 2;
    SwfMovie *mv = ui.movie(argv[0]);
    if (!mv) return 1;
    std::string ch = argv[1];
    const char *out = argv[2];
    float scale = 0.75f;
    u32 bg = 0x202020;
    SwfDrawOpts opt;
    for (int i = 3; i < argc; i++) {
        std::string a = argv[i];
        auto kv = [&](std::string s, std::string &k, std::string &v) {
            size_t e = s.find('=');
            k = s.substr(0, e);
            v = e == std::string::npos ? "" : s.substr(e + 1);
        };
        if (a == "--scale" && i + 1 < argc) scale = (float)atof(argv[++i]);
        else if (a == "--frame" && i + 1 < argc) opt.frame = (u32)atoi(argv[++i]);
        else if (a == "--bg" && i + 1 < argc) bg = (u32)strtoul(argv[++i], nullptr, 16);
        else if (a == "--hide" && i + 1 < argc) opt.hide.push_back(argv[++i]);
        else if ((a == "--text" || a == "--child") && i + 1 < argc) {
            std::string k, v;
            kv(argv[++i], k, v);
            if (a == "--text") opt.texts[k] = v;
            else opt.child_frames[k] = (u32)atoi(v.c_str());
        }
    }
    u16 id = 0;
    bool root = ch == "root";
    if (!root) {
        auto e = mv->exports.find(ch);
        id = e != mv->exports.end() ? e->second : (u16)atoi(ch.c_str());
    }
    SwfRect r;
    if (root) {
        r = mv->stage;
    } else if (!swf_bounds(*mv, id, opt.frame, ui, r)) {
        fprintf(stderr, "osk-hud: no bounds for %s\n", ch.c_str());
        return 1;
    }
    float k = scale / 20.f;
    int pad = 2;
    int w = (int)((r.xmax - r.xmin) * k) + 2 * pad, h = (int)((r.ymax - r.ymin) * k) + 2 * pad;
    if (w <= 0 || h <= 0 || w > 8192 || h > 8192) {
        fprintf(stderr, "osk-hud: bad size %dx%d\n", w, h);
        return 1;
    }
    SwfCanvas cv;
    cv.init(w, h);
    SwfMatrix m;
    m.a = m.d = k;
    m.tx = -r.xmin * k + pad;
    m.ty = -r.ymin * k + pad;
    SwfCxform cx;
    if (root) {
        SwfSprite &sp = mv->root;
        SwfSprite tmp = sp;
        mv->sprites[0xffff] = tmp;
        swf_draw(cv, *mv, 0xffff, m, cx, ui, opt);
        mv->sprites.erase(0xffff);
    } else {
        swf_draw(cv, *mv, id, m, cx, ui, opt);
    }
    std::vector<unsigned char> rgb((size_t)w * h * 3);
    float bgc[3] = {(float)((bg >> 16) & 255) / 255.f, (float)((bg >> 8) & 255) / 255.f, (float)(bg & 255) / 255.f};
    for (size_t i = 0; i < (size_t)w * h; i++) {
        float a = cv.px[i * 4 + 3];
        for (int c = 0; c < 3; c++) {
            float v = cv.px[i * 4 + c] + bgc[c] * (1 - a);
            rgb[i * 3 + c] = (unsigned char)std::min(255.f, std::max(0.f, v * 255.f + 0.5f));
        }
    }
    if (!osk::png_write(out, w, h, rgb.data())) return 1;
    printf("%s: %dx%d bounds (%.1f %.1f)-(%.1f %.1f) px\n", out, w, h, r.xmin / 20, r.ymin / 20, r.xmax / 20,
           r.ymax / 20);
    return 0;
}

// ---- bake ---------------------------------------------------------------------------------------------------
struct Img {
    int w = 0, h = 0;
    std::vector<u8> px;  // RGBA8 straight or A8
    bool a8 = false;
};

struct Placed {
    std::string name;
    Img img;
    float x = 0, y = 0;  // screen top-left
    u8 fill_mode = 0;
    float fill_x0 = 0, fill_x1 = 0;
    float aux[4] = {0, 0, 0, 0};
    u8 flags = 0;  // OSK_HUD_SPRITE_*
};

const std::map<std::string, std::string> *g_translate = nullptr;  // bake: "$KEY" texts drawn translated

constexpr float kScale = 0.75f;              // 1280x720 stage -> 960 wide
constexpr float kStageY = (544.f - 720.f * kScale) * 0.5f;  // stage y 0 on screen (showAll, centred)
constexpr int kMargin = 64;                  // canvas margin around the screen (elements may overhang)

// HUDMenu.InitExtensions (hudmenu.gfx ActionScript) pins these clips to the safe rect with MovieClip.Lock(pos):
// T/B set _y to the safe top/bottom, L/R set _x to the safe left/right, in the parent's coordinates. The safe rect
// is Stage.visibleRect inset by Stage.safeRect: TESV.exe defaults fSafeZoneX/Y(Wide) = 15 stage pixels. On the
// Vita the 1280x720 stage is shown 960 wide ("showAll"), so the visible rect is 1280 x 544/0.75 = 725.3 tall.
const std::map<std::string, std::string> kLocks = {
    {"Health", "B"},          {"Magica", "BL"},           {"Stamina", "BR"},
    {"TopLeftRefInstance", "TL"}, {"BottomRightRefInstance", "BR"}, {"BottomLeftLockInstance", "BL"},
    {"BottomRightLockInstance", "BR"}, {"ArrowInfoInstance", "BR"}, {"FavorBackButton_mc", "BR"},
    {"LocationLockBase", "TR"}, {"CompassShoutMeterHolder", "T"}, {"EnemyHealth_mc", "T"},
    {"MessagesBlock", "TL"},  {"SubtitleTextHolder", "B"}};
constexpr float kSafeZone = 15.f;  // stage px (TESV.exe default fSafeZoneX/Y/XWide/YWide)
constexpr float kVisH = 544.f / kScale;  // visible stage height on the 960x544 screen
constexpr float kVisY = (720.f - kVisH) * 0.5f;

void apply_lock(const std::string &pos, const SwfMatrix &parent_world, SwfMatrix &local) {
    float tlx = kSafeZone * 20.f, tly = (kVisY + kSafeZone) * 20.f;
    float brx = (1280.f - kSafeZone) * 20.f, bry = (kVisY + kVisH - kSafeZone) * 20.f;
    SwfMatrix inv = parent_world.inverse();
    float ax, ay, bx, by;
    inv.apply(tlx, tly, ax, ay);
    inv.apply(brx, bry, bx, by);
    if (pos == "T" || pos == "TL" || pos == "TR") local.ty = ay;
    if (pos == "B" || pos == "BL" || pos == "BR") local.ty = by;
    if (pos == "L" || pos == "TL" || pos == "BL") local.tx = ax;
    if (pos == "R" || pos == "TR" || pos == "BR") local.tx = bx;
}

// World matrix (stage twips) of a named instance path "A.B.C" from the root display list (frame 0 everywhere,
// except frames given in `frames` by instance name). Clips HUDMenu locks are moved like the ActionScript does.
bool find_instance(const SwfMovie &mv, const std::string &path, SwfMatrix &world, u16 &id,
                   const std::map<std::string, u32> &frames) {
    const SwfSprite *sp = &mv.root;
    SwfMatrix m;
    size_t start = 0;
    u32 frame = 0;
    int level = 0;
    for (;;) {
        size_t dot = path.find('.', start);
        std::string part = path.substr(start, dot == std::string::npos ? std::string::npos : dot - start);
        if (!sp || sp->frames.empty()) return false;
        const auto &dl = sp->frames[std::min<size_t>(frame, sp->frames.size() - 1)];
        const SwfPlace *hit = nullptr;
        for (auto &kv : dl)
            if (kv.second.name == part) hit = &kv.second;
        if (!hit) return false;
        SwfMatrix local = hit->m;
        auto lk = kLocks.find(part);
        if (level == 1 && lk != kLocks.end()) apply_lock(lk->second, m, local);  // children of HUDMovieBaseInstance
        if (level == 1 && part == "QuestUpdateBaseInstance") {
            // InitExtensions: QuestUpdateBaseInstance._y = CompassShoutMeterHolder._y (after Lock("T")) + the authored
            // offset between them, i.e. it moves with the compass (T-HUD2; T-HUD left it at its authored y).
            for (auto &kv : dl)
                if (kv.second.name == "CompassShoutMeterHolder") {
                    SwfMatrix c = kv.second.m;
                    apply_lock("T", m, c);
                    local.ty += c.ty - kv.second.m.ty;
                }
        }
        m = m.mul(local);
        auto f = frames.find(part);
        frame = f == frames.end() ? 0 : f->second;
        level++;
        if (dot == std::string::npos) {
            world = m;
            id = hit->id;
            return true;
        }
        auto s = mv.sprites.find(hit->id);
        sp = s == mv.sprites.end() ? nullptr : &s->second;
        start = dot + 1;
    }
}

SwfMatrix screen_matrix() {
    SwfMatrix s;
    s.a = s.d = kScale / 20.f;
    s.tx = kMargin;
    s.ty = kStageY + kMargin;
    return s;
}

// Renders character `id` with stage-space matrix `world` onto a margin canvas and crops to its alpha bounds.
bool render_cropped(Interface &ui, const SwfMovie &mv, u16 id, const SwfMatrix &world, const SwfDrawOpts &opt,
                    Img &out, float &sx, float &sy, int force_x0 = -1, int force_x1 = -1, int canvas_w = 0,
                    float shift_x = 0) {
    SwfCanvas cv;
    int W = canvas_w ? canvas_w : 960 + 2 * kMargin, H = 544 + 2 * kMargin;
    cv.init(W, H);
    SwfCxform cx;
    SwfMatrix sm = screen_matrix();
    sm.tx += shift_x;
    SwfDrawOpts o2 = opt;
    if (!o2.translate) o2.translate = g_translate;
    swf_draw(cv, mv, id, sm.mul(world), cx, ui, o2);
    int x0 = W, y0 = H, x1 = -1, y1 = -1;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
            if (cv.px[((size_t)y * W + x) * 4 + 3] > 1.f / 255.f) {
                x0 = std::min(x0, x);
                y0 = std::min(y0, y);
                x1 = std::max(x1, x);
                y1 = std::max(y1, y);
            }
    if (x1 < 0) return false;
    if (force_x0 >= 0) {
        x0 = force_x0;
        x1 = force_x1;
    }
    // 1 px transparent border for bilinear sampling
    x0 = std::max(0, x0 - 1);
    y0 = std::max(0, y0 - 1);
    x1 = std::min(W - 1, x1 + 1);
    y1 = std::min(H - 1, y1 + 1);
    out.w = x1 - x0 + 1;
    out.h = y1 - y0 + 1;
    out.px.assign((size_t)out.w * out.h * 4, 0);
    for (int y = 0; y < out.h; y++)
        for (int x = 0; x < out.w; x++) {
            const float *p = &cv.px[((size_t)(y + y0) * W + (x + x0)) * 4];
            u8 *o = &out.px[((size_t)y * out.w + x) * 4];
            float a = p[3];
            for (int c = 0; c < 3; c++) o[c] = (u8)std::min(255.f, a > 0 ? p[c] / a * 255.f + 0.5f : 0.f);
            o[3] = (u8)std::min(255.f, a * 255.f + 0.5f);
        }
    sx = (float)(x0 - kMargin) - shift_x;
    sy = (float)(y0 - kMargin);
    return true;
}

bool bake_instance(Interface &ui, const SwfMovie &mv, const std::string &name, const std::string &path, u32 frame,
                   const std::map<std::string, u32> &child_frames, const std::vector<std::string> &hide,
                   std::vector<Placed> &out, Placed **res = nullptr) {
    SwfMatrix w;
    u16 id;
    if (!find_instance(mv, path, w, id, {})) {
        fprintf(stderr, "osk-hud: bake %s: instance %s not found\n", name.c_str(), path.c_str());
        return false;
    }
    SwfDrawOpts opt;
    opt.frame = frame;
    opt.child_frames = child_frames;
    opt.hide = hide;
    Placed p;
    p.name = name;
    if (!render_cropped(ui, mv, id, w, opt, p.img, p.x, p.y)) {
        fprintf(stderr, "osk-hud: bake %s: empty\n", name.c_str());
        return false;
    }
    out.push_back(std::move(p));
    if (res) *res = &out.back();
    return true;
}

// Meter: bakes "<name>_empty" and "<name>_full" at the same rect, finds the fill span and the shrink mode from a
// half-full render.
bool bake_meter(Interface &ui, const SwfMovie &mv, const std::string &name, const std::string &path, u32 frame,
                const std::string &meter_inst, u32 full_frame, u32 empty_frame, const std::vector<std::string> &hide,
                std::vector<Placed> &out) {
    SwfMatrix w;
    u16 id;
    if (!find_instance(mv, path, w, id, {})) {
        fprintf(stderr, "osk-hud: bake %s: instance %s not found\n", name.c_str(), path.c_str());
        return false;
    }
    auto render = [&](u32 mf, Img &img, float &x, float &y, int fx0, int fx1) {
        SwfDrawOpts opt;
        opt.frame = frame;
        if (meter_inst.empty())
            opt.frame = mf;
        else
            opt.child_frames[meter_inst] = mf;
        opt.hide = hide;
        return render_cropped(ui, mv, id, w, opt, img, x, y, fx0, fx1);
    };
    Placed full, empty, half;
    if (!render(full_frame, full.img, full.x, full.y, -1, -1)) {
        fprintf(stderr, "osk-hud: bake %s: full frame %u is empty\n", name.c_str(), full_frame);
        return false;
    }
    // same crop for all three: re-render with the full bar's horizontal extent
    int fx0 = (int)full.x + kMargin + 1, fx1 = fx0 + full.img.w - 3;
    auto brightness = [&](const Img &e) {  // sum of premultiplied luminance: the fill is the bright part
        double sum = 0;
        for (size_t i = 0; i + 3 < e.px.size(); i += 4)
            sum += (0.3 * e.px[i] + 0.59 * e.px[i + 1] + 0.11 * e.px[i + 2]) * e.px[i + 3] / 255.0;
        return sum;
    };
    // The last frames of some meters fade out or loop back to full: search the 16 frames before `empty_frame`
    // for the emptiest (darkest) drawn frame.
    int step = empty_frame > full_frame ? -1 : 1;
    u32 ef = full_frame;
    double best = 1e30;
    for (int k = 0; k < 16; k++) {
        u32 f = (u32)((int)empty_frame + k * step);
        if (f == full_frame) break;
        Img e;
        float ex, ey;
        if (!render(f, e, ex, ey, fx0, fx1)) continue;
        double sp = brightness(e);
        if (sp < best) {
            best = sp;
            ef = f;
            empty.img = std::move(e);
            empty.x = ex;
            empty.y = ey;
        }
    }
    if (ef != empty_frame) printf("meter %s: empty frame %u replaced by %u\n", name.c_str(), empty_frame, ef);
    if (ef == full_frame || !render((full_frame + ef) / 2, half.img, half.x, half.y, fx0, fx1)) {
        fprintf(stderr, "osk-hud: bake %s: no empty frame\n", name.c_str());
        return false;
    }
    if (full.img.h != empty.img.h || full.y != empty.y || half.img.h != full.img.h) {
        // vertical extents differ: use the union by rendering again with the larger height is overkill; accept
        fprintf(stderr, "osk-hud: bake %s: full/empty heights differ (%d/%d)\n", name.c_str(), full.img.h, empty.img.h);
    }
    int W = full.img.w, H = std::min({full.img.h, empty.img.h, half.img.h});
    auto diff_cols = [&](const Img &a, const Img &b, int &c0, int &c1) {
        c0 = W;
        c1 = -1;
        for (int x = 0; x < W; x++)
            for (int y = 0; y < H; y++) {
                const u8 *p = &a.px[((size_t)y * a.w + x) * 4], *q = &b.px[((size_t)y * b.w + x) * 4];
                int d = 0;
                for (int c = 0; c < 4; c++) d += std::abs((int)p[c] - (int)q[c]);
                if (d > 24) {
                    c0 = std::min(c0, x);
                    c1 = std::max(c1, x);
                    break;
                }
            }
    };
    int f0, f1, h0, h1;
    diff_cols(full.img, empty.img, f0, f1);
    {  // (the Special Edition once: another clip lay over the bar, and it looked full however empty it was)
        const size_t at = ((size_t)(H / 2) * full.img.w + W / 4) * 4, ae = ((size_t)(H / 2) * empty.img.w + W / 4) * 4;
        if (!memcmp(&full.img.px[at], &empty.img.px[ae], 4)) {
            fprintf(stderr, "osk-hud: bake %s: looks the same full and empty\n", name.c_str());
            return false;
        }
    }
    diff_cols(half.img, empty.img, h0, h1);
    full.name = name + "_full";
    empty.name = name + "_empty";
    if (f1 >= f0) {
        full.fill_x0 = (float)f0;
        full.fill_x1 = (float)f1 + 1;
        float c = (f0 + f1) * 0.5f, hc = (h0 + h1) * 0.5f, span = (float)(f1 - f0);
        if (h1 < h0)
            full.fill_mode = OSK_HUD_FILL_CENTER;
        else if (std::fabs(hc - c) < span * 0.1f)
            full.fill_mode = OSK_HUD_FILL_CENTER;
        else
            full.fill_mode = hc < c ? OSK_HUD_FILL_LEFT : OSK_HUD_FILL_RIGHT;
    }
    printf("meter %-10s %3dx%-3d at (%.0f, %.0f) fill %d..%d half %d..%d mode %u\n", name.c_str(), W, H, full.x, full.y,
           f0, f1, h0, h1, full.fill_mode);
    out.push_back(std::move(empty));
    out.push_back(std::move(full));
    return true;
}

// Shelf packer into a fixed-width atlas; returns the height used.
struct Packer {
    int W, x = 0, y = 0, row = 0;
    explicit Packer(int w) : W(w) {}
    bool place(int w, int h, int &ox, int &oy) {
        if (w > W) return false;
        if (x + w > W) {
            x = 0;
            y += row;
            row = 0;
        }
        ox = x;
        oy = y;
        x += w;
        row = std::max(row, h);
        return true;
    }
    int height() const { return y + row; }
};

struct BakedFont {
    std::string sym;
    float size;
    std::vector<OskHudGlyph> glyphs;
    float ascent, descent, line;
    std::vector<Img> bitmaps;  // per glyph A8
    std::vector<OskHudKern> kern;  // font index filled in by write_art
};

// The A8 picture of a glyph at `k` px per font unit, and where it sits from the pen; false = too large. No outline: 0 x 0.
bool glyph_picture(const SwfGlyph &g, float k, Img &bm, s8 &x_off, s8 &y_off) {
    float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f;  // its bounds (font units, y down) from its edges
    for (auto &e : g.edges) {
        x0 = std::min({x0, e.x0, e.x1, e.cx});
        x1 = std::max({x1, e.x0, e.x1, e.cx});
        y0 = std::min({y0, e.y0, e.y1, e.cy});
        y1 = std::max({y1, e.y0, e.y1, e.cy});
    }
    bm.a8 = true;
    if (!(x1 > x0 && y1 > y0)) return true;
    int gx0 = (int)std::floor(x0 * k) - 1, gy0 = (int)std::floor(y0 * k) - 1;
    int gx1 = (int)std::ceil(x1 * k) + 1, gy1 = (int)std::ceil(y1 * k) + 1;
    bm.w = gx1 - gx0;
    bm.h = gy1 - gy0;
    if (bm.w > 255 || bm.h > 255 || gx0 < -128 || gy0 < -128 || gx0 > 127 || gy0 > 127) {
        bm = Img();
        return false;
    }
    SwfMatrix m;
    m.a = m.d = k;
    m.tx = (float)-gx0;
    m.ty = (float)-gy0;
    std::vector<float> cov;
    swf_raster_glyph(g, m, bm.w, bm.h, cov, 8);
    bm.px.resize(cov.size());
    for (size_t i = 0; i < cov.size(); i++) bm.px[i] = (u8)std::lround(std::min(1.f, cov[i]) * 255.f);
    x_off = (s8)gx0;
    y_off = (s8)gy0;
    return true;
}

bool bake_font(Interface &ui, const std::string &sym, float size_px, BakedFont &bf, bool upper_only = false) {
    const SwfMovie *owner = nullptr;
    const SwfFont *f = ui.font_symbol(sym, &owner);
    if (!f) {
        fprintf(stderr, "osk-hud: font %s not found\n", sym.c_str());
        return false;
    }
    bf.sym = sym;
    bf.size = size_px;
    float k = size_px / f->em();
    bf.ascent = f->ascent * k;
    bf.descent = f->descent * k;
    bf.line = (f->ascent + f->descent + f->leading) * k;
    for (auto &kp : f->kerning) {  // T-HUD2
        OskHudKern kr{};
        kr.left = (u16)(kp.first >> 16);
        kr.right = (u16)(kp.first & 0xFFFF);
        long a = std::lround(kp.second * k * 16.f);
        if (!a) continue;
        kr.adjust_q4 = (s16)std::max(-32768L, std::min(32767L, a));
        bf.kern.push_back(kr);
    }
    std::sort(bf.kern.begin(), bf.kern.end(),
              [](const OskHudKern &a, const OskHudKern &b) { return a.left != b.left ? a.left < b.left : a.right < b.right; });
    std::vector<const SwfGlyph *> order;
    for (auto &g : f->glyphs) order.push_back(&g);
    std::sort(order.begin(), order.end(), [](const SwfGlyph *a, const SwfGlyph *b) { return a->code < b->code; });
    for (const SwfGlyph *g : order) {
        if (!ui.shared.empty() && g->code > 0x7E && (ui.shared.count(g->code) || !ui.letters.count(g->code))) continue;  // letters.osk has them
        if (upper_only && (osk_letter_upper(g->code) != g->code || (g->code > 0x7E && !ui.letters.count(g->code)))) continue;  // upper-cased titles
        OskHudGlyph og{};
        og.code = g->code;
        og.advance_q4 = (u16)std::lround(std::max(0.f, g->advance * k * 16.f));
        Img bm;
        if (!glyph_picture(*g, k, bm, og.x_off, og.y_off)) continue;
        og.w = (u8)bm.w;
        og.h = (u8)bm.h;
        bf.glyphs.push_back(og);
        bf.bitmaps.push_back(std::move(bm));
    }
    return true;
}
// Text anchors: "text_<name>" sprites with no pixels (w = h = 0): x, y = screen top-left of the edit text box,
// aux = {box width, box height, font px, align (0 left 1 right 2 centre)}; fill_x0 = colour (as float bits).
void anchor_from(const SwfMovie &mv, const std::string &name, const SwfMatrix &w, u16 id, std::vector<Placed> &out);

void bake_text_anchor(const SwfMovie &mv, const std::string &name, const std::string &path, std::vector<Placed> &out,
                      const std::map<std::string, u32> &frames = {}) {
    SwfMatrix w;
    u16 id;
    if (!find_instance(mv, path, w, id, frames)) {
        fprintf(stderr, "osk-hud: text %s: instance %s not found\n", name.c_str(), path.c_str());
        return;
    }
    anchor_from(mv, name, w, id, out);
}

// Text anchor of edit text `id` placed with stage matrix `w` (see bake_text_anchor).
void anchor_from(const SwfMovie &mv, const std::string &name, const SwfMatrix &w, u16 id, std::vector<Placed> &out) {
    Placed p;
    p.name = name;
    float ax, ay, bx, by, fs = 0;
    u8 align = 0;
    u32 col = 0xffffffffu;
    SwfRect b;
    auto et = mv.edit_texts.find(id);
    if (et != mv.edit_texts.end()) {
        b = et->second.bounds;
        float ps = std::sqrt(std::fabs(w.a * w.d - w.b * w.c));
        fs = et->second.height / 20.f * kScale * ps;  // parents' scale too
        p.fill_x1 = et->second.letter_spacing * kScale * ps;  // T-HUD2: Flash letterSpacing (stage px per glyph)
        p.flags = et->second.kerning ? OSK_HUD_SPRITE_KERN : 0;
        align = et->second.align;
        col = et->second.rgba;
        // HTML default text carries the real alignment
        if (et->second.text.find("align=\"center\"") != std::string::npos) align = 2;
        else if (et->second.text.find("align=\"right\"") != std::string::npos) align = 1;
    } else {
        b.xmin = b.ymin = b.xmax = b.ymax = 0;  // a sprite: its origin
    }
    SwfMatrix sm = screen_matrix().mul(w);
    sm.apply(b.xmin, b.ymin, ax, ay);
    sm.apply(b.xmax, b.ymax, bx, by);
    p.x = ax - kMargin;
    p.y = ay - kMargin;
    p.aux[0] = bx - ax;
    p.aux[1] = by - ay;
    p.aux[2] = fs;
    p.aux[3] = align;
    memcpy(&p.fill_x0, &col, 4);
    printf("text %-16s at (%.1f, %.1f) %.1fx%.1f font %.1f px align %u colour %08x spacing %.2f%s\n", name.c_str(), p.x, p.y,
           p.aux[0], p.aux[1], fs, align, col, p.fill_x1, p.flags & OSK_HUD_SPRITE_KERN ? " kern" : "");
    out.push_back(std::move(p));
}

// Stepped animation: "<name>_<i>" for i in 0..n-1 at frames f0 + (f1 - f0) * i / (n - 1), same crop.
void bake_steps(Interface &ui, const SwfMovie &mv, const std::string &name, const std::string &path, u32 f0, u32 f1,
                int n, std::vector<Placed> &out) {
    SwfMatrix w;
    u16 id;
    if (!find_instance(mv, path, w, id, {})) return;
    // union crop over the frames
    int ux0 = 1 << 30, ux1 = -1;
    for (int i = 0; i < n; i++) {
        SwfDrawOpts opt;
        opt.frame = f0 + (u32)((int)(f1 - f0) * i / (n - 1));
        Img img;
        float x, y;
        if (render_cropped(ui, mv, id, w, opt, img, x, y)) {
            ux0 = std::min(ux0, (int)x + kMargin + 1);
            ux1 = std::max(ux1, (int)x + kMargin + img.w - 2);
        }
    }
    for (int i = 0; i < n && ux1 >= 0; i++) {
        SwfDrawOpts opt;
        opt.frame = f0 + (u32)((int)(f1 - f0) * i / (n - 1));
        Placed p;
        p.name = name + "_" + std::to_string(i);
        if (render_cropped(ui, mv, id, w, opt, p.img, p.x, p.y, ux0, ux1)) out.push_back(std::move(p));
    }
}

// Packs sprites (image 0, RGBA art atlas) and fonts (image 1, A8 glyph atlas) into one OSKU file.
int write_art(std::vector<Placed> &sp, std::vector<BakedFont> &fonts, const char *out_path, const char *preview) {
    // Pack: image 0 = RGBA art atlas, image 1 = A8 glyph atlas.
    const int AW = 1024;
    std::vector<int> order(sp.size());
    for (size_t i = 0; i < sp.size(); i++) order[i] = (int)i;
    std::sort(order.begin(), order.end(), [&](int a, int b) { return sp[a].img.h > sp[b].img.h; });
    Packer pk(AW);
    std::vector<std::pair<int, int>> at(sp.size());
    for (int i : order)
        if (sp[i].img.w && !pk.place(sp[i].img.w + 1, sp[i].img.h + 1, at[i].first, at[i].second)) {
            fprintf(stderr, "osk-hud: %s does not fit (%d px wide)\n", sp[i].name.c_str(), sp[i].img.w);
            return 1;
        }
    int AH = (pk.height() + 7) & ~7;  // T-HUD2: linear GXM textures need no power-of-two height (saves ~0.75 MB)
    std::vector<u8> art((size_t)AW * AH * 4, 0);
    for (size_t i = 0; i < sp.size(); i++)
        for (int y = 0; y < sp[i].img.h; y++)
            memcpy(&art[((size_t)(at[i].second + y) * AW + at[i].first) * 4], &sp[i].img.px[(size_t)y * sp[i].img.w * 4],
                   (size_t)sp[i].img.w * 4);
    const int GW = 512;
    Packer gp(GW);
    std::vector<OskHudGlyph> glyphs;
    std::vector<OskHudFont> font_tab;
    struct GPos {
        size_t f, g;
        int x, y;
    };
    std::vector<GPos> gpos;
    for (size_t f = 0; f < fonts.size(); f++)
        for (size_t g = 0; g < fonts[f].glyphs.size(); g++) {
            const Img &b = fonts[f].bitmaps[g];
            int x = 0, y = 0;
            if (b.w && !gp.place(b.w + 1, b.h + 1, x, y)) return 1;
            gpos.push_back({f, g, x, y});
        }
    int GH = (gp.height() + 7) & ~7;
    std::vector<u8> gat((size_t)GW * GH, 0);
    size_t gi = 0;
    for (size_t f = 0; f < fonts.size(); f++) {
        OskHudFont of{};
        snprintf(of.name, sizeof of.name, "%s", fonts[f].sym.c_str());
        of.size_px = (u16)std::lround(fonts[f].size);
        of.image = 1;
        of.first_glyph = (u32)glyphs.size();
        of.glyph_count = (u32)fonts[f].glyphs.size();
        of.ascent = fonts[f].ascent;
        of.descent = fonts[f].descent;
        of.line_height = fonts[f].line;
        for (size_t g = 0; g < fonts[f].glyphs.size(); g++, gi++) {
            OskHudGlyph og = fonts[f].glyphs[g];
            const Img &b = fonts[f].bitmaps[g];
            og.u = (u16)gpos[gi].x;
            og.v = (u16)gpos[gi].y;
            for (int y = 0; y < b.h; y++) memcpy(&gat[(size_t)(og.v + y) * GW + og.u], &b.px[(size_t)y * b.w], b.w);
            glyphs.push_back(og);
        }
        font_tab.push_back(of);
    }
    // File.
    std::vector<OskHudSprite> stab;
    for (size_t i = 0; i < sp.size(); i++) {
        OskHudSprite s{};
        snprintf(s.name, sizeof s.name, "%s", sp[i].name.c_str());
        s.image = 0;
        s.fill_mode = sp[i].fill_mode;
        s.u = (u16)at[i].first;
        s.v = (u16)at[i].second;
        s.w = (u16)sp[i].img.w;
        s.h = (u16)sp[i].img.h;
        s.x = sp[i].x;
        s.y = sp[i].y;
        s.fill_x0 = sp[i].fill_x0;
        s.fill_x1 = sp[i].fill_x1;
        s.flags = sp[i].flags;
        memcpy(s.aux, sp[i].aux, sizeof s.aux);
        stab.push_back(s);
    }
    std::sort(stab.begin(), stab.end(), [](const OskHudSprite &a, const OskHudSprite &b) { return strcmp(a.name, b.name) < 0; });
    std::vector<u8> file(sizeof(OskHudFile));
    auto align = [&](size_t a) {
        while (file.size() % a) file.push_back(0);
    };
    auto append = [&](const void *p, size_t n) {
        size_t o = file.size();
        file.insert(file.end(), (const u8 *)p, (const u8 *)p + n);
        return (u32)o;
    };
    OskHudFile hdr{};
    hdr.magic = OSK_HUD_FILE_MAGIC;
    hdr.version = OSK_HUD_FILE_VERSION;
    hdr.stage_scale = kScale;
    hdr.stage_y = kStageY;
    for (auto &s : stab)
        if (!strcmp(s.name, "compass_strip")) {
            hdr.compass_px_per_rad = s.aux[2];
            hdr.compass_north_x = s.aux[3];
        }
    OskHudImage imgs[2] = {};
    imgs[0].width = (u16)AW;
    imgs[0].height = (u16)AH;
    imgs[0].format = OSK_HUD_IMG_RGBA8;
    imgs[0].filter = 1;
    imgs[1].width = (u16)GW;
    imgs[1].height = (u16)GH;
    imgs[1].format = OSK_HUD_IMG_A8;
    imgs[1].filter = 0;
    align(4);
    hdr.images_off = (u32)file.size();
    file.resize(file.size() + sizeof imgs);
    align(4);
    hdr.sprites_off = append(stab.data(), stab.size() * sizeof(OskHudSprite));
    hdr.sprite_count = (u16)stab.size();
    align(4);
    hdr.fonts_off = append(font_tab.data(), font_tab.size() * sizeof(OskHudFont));
    hdr.font_count = (u16)font_tab.size();
    align(4);
    hdr.glyphs_off = append(glyphs.data(), glyphs.size() * sizeof(OskHudGlyph));
    hdr.glyph_count = (u32)glyphs.size();
    std::vector<OskHudKern> kern;
    for (size_t f = 0; f < fonts.size(); f++)
        for (OskHudKern k : fonts[f].kern) {
            k.font = (u16)f;
            kern.push_back(k);
        }
    align(4);
    hdr.kern_off = kern.empty() ? 0 : append(kern.data(), kern.size() * sizeof(OskHudKern));
    hdr.kern_count = (u32)kern.size();
    align(128);
    imgs[0].data_off = append(art.data(), art.size());
    imgs[0].data_size = (u32)art.size();
    align(128);
    imgs[1].data_off = append(gat.data(), gat.size());
    imgs[1].data_size = (u32)gat.size();
    hdr.image_count = 2;
    memcpy(&file[hdr.images_off], imgs, sizeof imgs);
    memcpy(file.data(), &hdr, sizeof hdr);
    FILE *f = fopen(out_path, "wb");
    if (!f || fwrite(file.data(), 1, file.size(), f) != file.size()) {
        fprintf(stderr, "osk-hud: cannot write %s\n", out_path);
        if (f) fclose(f);
        return 1;
    }
    fclose(f);
    printf("%s: %zu bytes, %zu sprites, art %dx%d, %zu fonts, %zu glyphs, %u kerning pairs, glyph atlas %dx%d\n", out_path,
           file.size(), stab.size(), AW, AH, font_tab.size(), glyphs.size(), hdr.kern_count, GW, GH);
    for (auto &s : stab)
        printf("  sprite %-22s %3ux%-3u at (%6.1f, %6.1f) fill %u %.0f..%.0f\n", s.name, s.w, s.h, s.x, s.y, s.fill_mode,
               s.fill_x0, s.fill_x1);
    if (preview) {
        std::vector<unsigned char> rgb((size_t)AW * AH * 3);
        for (size_t i = 0; i < (size_t)AW * AH; i++) {
            float a = art[i * 4 + 3] / 255.f;
            for (int c = 0; c < 3; c++) rgb[i * 3 + c] = (unsigned char)(art[i * 4 + c] * a + 0x40 * (1 - a));
        }
        osk::png_write(preview, AW, AH, rgb.data());
    }
    return 0;
}

int cmd_bake(Interface &ui, const char *out_path, const char *preview) {
    SwfMovie *mv = ui.movie("exported/hudmenu.gfx");
    if (!mv) return 1;
    g_translate = &ui.translate;  // "$Level Progress" -> "Level Progress" in baked sprites
    const std::string R = "HUDMovieBaseInstance.";
    std::vector<Placed> sp;
    std::vector<std::string> no_hide;
    // Compass: frame (strip hidden), direction strip (unmasked), mask window.
    bake_instance(ui, *mv, "compass_frame", R + "CompassShoutMeterHolder.Compass", 0, {}, {"DirectionRect", "CompassMask_mc", "CompassTemperatureHolderInstance"},
                  sp);
    {
        SwfMatrix cw, dw0, dw1, mw;
        u16 cid, did, mid;
        find_instance(*mv, R + "CompassShoutMeterHolder.Compass", cw, cid, {});
        const SwfSprite &cs = mv->sprites.at(cid);
        const SwfPlace *d0 = nullptr, *d1 = nullptr, *mk = nullptr;
        for (auto &kv : cs.frames[0])
            if (kv.second.name == "DirectionRect") d0 = &kv.second;
            else if (kv.second.name == "CompassMask_mc") mk = &kv.second;
        if (cs.frames.size() > 1)
            for (auto &kv : cs.frames[1])
                if (kv.second.name == "DirectionRect") d1 = &kv.second;
        if (d0 && mk) {
            did = d0->id;
            dw0 = cw.mul(d0->m);
            Placed strip;
            SwfDrawOpts opt;
            opt.hide = {"MarkerHolder", "QuestHolder"};
            SwfRect sb;
            swf_bounds(*mv, did, 0, ui, sb);
            float lx, ly;
            screen_matrix().mul(dw0).apply(sb.xmin, sb.ymin, lx, ly);
            float shift = -(lx - kMargin);  // strip left edge -> canvas x = kMargin
            int cw_px = (int)((sb.xmax - sb.xmin) / 20.f * kScale) + 2 * kMargin;
            if (render_cropped(ui, *mv, did, dw0, opt, strip.img, strip.x, strip.y, -1, -1, cw_px, shift)) {
                strip.name = "compass_strip";
                // scroll rate: DirectionRect x at frame Zero vs ThreeSixty
                float x0 = d0->m.tx, x1 = d1 ? d1->m.tx : x0;
                float px_per_rad = std::fabs(x1 - x0) / 20.f * kScale / 6.2831853f;
                SwfRect mb;
                mid = mk->id;
                mw = cw.mul(mk->m);
                swf_bounds(*mv, mid, 0, ui, mb);
                float ax, ay, bx, by;
                screen_matrix().mul(mw).apply(mb.xmin, mb.ymin, ax, ay);
                screen_matrix().mul(mw).apply(mb.xmax, mb.ymax, bx, by);
                strip.aux[0] = ax - kMargin;
                strip.aux[1] = bx - kMargin;
                strip.aux[2] = px_per_rad;
                // north: strip x of the frame-0 placement under the window centre
                float centre = (strip.aux[0] + strip.aux[1]) * 0.5f;
                strip.aux[3] = centre - strip.x;
                printf("compass strip %dx%d at (%.0f, %.0f) window %.1f..%.1f px/rad %.2f north_x %.1f (dx %.1f px)\n",
                       strip.img.w, strip.img.h, strip.x, strip.y, strip.aux[0], strip.aux[1], px_per_rad, strip.aux[3],
                       (x1 - x0) / 20.f * kScale);
                sp.push_back(std::move(strip));
            }
            // Compass markers ('Compass Marker' symbol frames: Quest 0, QuestDoor 1, Enemy 3, location types 4..70,
            // undiscovered 71..): drawn at the strip origin; aux[0] = sprite x - marker origin x (screen px).
            auto ex = mv->exports.find("Compass Marker");
            if (ex != mv->exports.end()) {
                float ox, oy;
                screen_matrix().mul(dw0).apply(0, 0, ox, oy);
                ox -= kMargin;
                const SwfSprite &ms = mv->sprites.at(ex->second);
                std::vector<std::pair<std::string, u32>> want = {{"marker_quest", 0}, {"marker_questdoor", 1}, {"marker_enemy", 3},
                                                                 {"marker_playerset", 2}};
                for (u32 f = 4; f < ms.frames.size() && f < 71; f++) want.push_back({"marker_loc_" + std::to_string(f - 4), f});
                for (u32 f = 71; f < ms.frames.size(); f++) want.push_back({"marker_unk_" + std::to_string(f - 71), f});  // T-HUD2
                for (auto &w : want) {
                    Placed mp;
                    SwfDrawOpts mo;
                    mo.frame = w.second;
                    if (!render_cropped(ui, *mv, ex->second, dw0, mo, mp.img, mp.x, mp.y)) continue;
                    mp.name = w.first;
                    mp.aux[0] = mp.x - ox;
                    sp.push_back(std::move(mp));
                }
                printf("compass markers: %zu frames, origin (%.1f, %.1f)\n", ms.frames.size(), ox, oy - kMargin);
            }
        }
    }
    // (the Special Edition's movie has Survival Mode's loss over each bar, full as it stands there: it would hide the bar)
    std::vector<std::string> flash = {"MagickaFlashInstance", "StaminaFlashInstance", "HealthPenaltyMeter_mc", "MagickaPenaltyMeter_mc",
                                      "StaminaPenaltyMeter_mc"};
    bake_meter(ui, *mv, "health", R + "Health", 99, "HealthLeft", 0, 199, flash, sp);
    bake_meter(ui, *mv, "magicka", R + "Magica", 39, "MagickaMeter_mc", 0, 199, flash, sp);
    bake_meter(ui, *mv, "stamina", R + "Stamina", 39, "StaminaMeter_mc", 0, 199, flash, sp);
    // Survival Mode: what cold, exhaustion and hunger take of the bars (full; the engine shows a part of its columns), and the four
    // pictures at the compass's ends, each where it is fully there (fire and freezing lie over warm and cold)
    SwfMatrix none;
    u16 pid;
    if (find_instance(*mv, R + "Health.HealthPenaltyMeter_mc", none, pid, {})) {
        bake_instance(ui, *mv, "penalty_health", R + "Health.HealthPenaltyMeter_mc", 0, {}, {}, sp);
        bake_instance(ui, *mv, "penalty_magicka", R + "Magica.MagickaPenaltyMeter_mc", 0, {}, {}, sp);
        bake_instance(ui, *mv, "penalty_stamina", R + "Stamina.StaminaPenaltyMeter_mc", 0, {}, {}, sp);
        const std::string T = R + "CompassShoutMeterHolder.Compass.CompassTemperatureHolderInstance";
        bake_instance(ui, *mv, "temp_fire", T, 1, {}, {}, sp);
        bake_instance(ui, *mv, "temp_warm", T, 20, {}, {}, sp);
        bake_instance(ui, *mv, "temp_cold", T, 60, {}, {}, sp);
        bake_instance(ui, *mv, "temp_freezing", T, 80, {}, {}, sp);
    }
    bake_meter(ui, *mv, "enemy", R + "EnemyHealth_mc", 0, "", 0, 199, {"BracketsInstance"}, sp);
    bake_instance(ui, *mv, "enemy_brackets", R + "EnemyHealth_mc.BracketsInstance", 99, {}, {"RolloverNameInstance"}, sp);
    bake_steps(ui, *mv, "shout", R + "CompassShoutMeterHolder.ShoutMeterInstance", 2, 149, 8, sp);
    // Sneak eye: StealthMeterInstance.SneakAnimInstance 'invisible' (frame 0, closed) .. 'visible' (frame 99, open),
    // the detection level picks the step; [HIDDEN] / [CAUTION] / [DETECTED] in SneakTextInstance under it.
    bake_steps(ui, *mv, "sneak", R + "StealthMeterInstance.SneakAnimInstance", 0, 99, 9, sp);
    bake_text_anchor(*mv, "text_sneak", R + "StealthMeterInstance.SneakTextHolder.SneakTextClip.SneakTextInstance", sp);
    bake_instance(ui, *mv, "crosshair", R + "Crosshair", 0, {}, {}, sp);
    bake_instance(ui, *mv, "crosshair_target", R + "Crosshair", 1, {}, {}, sp);
    bake_text_anchor(*mv, "text_rollover", R + "RolloverNameInstance", sp);
    bake_text_anchor(*mv, "text_activate", R + "ActivateButton_tf", sp);
    bake_text_anchor(*mv, "text_enemy", R + "EnemyHealth_mc.BracketsInstance.RolloverNameInstance", sp);
    bake_text_anchor(*mv, "text_location", R + "LocationLockBase.LocationNameBase.LocationTextBase.LocationTextInstance", sp);
    bake_text_anchor(*mv, "text_subtitle", R + "SubtitleTextHolder.textField", sp);
    bake_text_anchor(*mv, "text_messages", R + "MessagesBlock", sp);
    // Quest updates (QuestNotification): the letter box of the AnimatedLetter clip as authored (x -23 in
    // QuestUpdateBaseInstance; ShowLetter re-places each duplicate's _x), the QuestUpdateBaseInstance origin, and the
    // objective text box at rest in position one (ObjectiveLine frame 24 = end of the OutToPositionOne slide).
    bake_text_anchor(*mv, "text_quest_letter", R + "QuestUpdateBaseInstance.AnimatedLetter_mc.Letter_mc.LetterTextInstance", sp);
    // A word of power learned (SHOUT_UPDATE): the word under the shout's name, in the letters of the dragons
    bake_text_anchor(*mv, "text_dragon_letter", R + "QuestUpdateBaseInstance.ShoutAnimatedLetter.Letter_mc.LetterTextInstance", sp);
    bake_text_anchor(*mv, "quest_origin", R + "QuestUpdateBaseInstance", sp);
    bake_text_anchor(*mv, "text_objective",
                     R + "QuestUpdateBaseInstance.ObjectiveLineInstance.ObjectiveTextFieldInstance.TextFieldInstance", sp,
                     {{"ObjectiveLineInstance", 24}});
    // ---- T-HUD2 additions (see INTERFACES.md "HUD audit T-HUD2")
    // Enchantment charge meters (HUDMenu LeftChargeMeter / RightChargeMeter: ChargeMeter_mc Full 0 .. Empty 199),
    // drawn at frame 99 of their fade timeline (fully faded in).
    bake_meter(ui, *mv, "charge_l", R + "BottomLeftLockInstance.LeftHandChargeMeterInstance", 99, "ChargeMeter_mc", 0, 199, no_hide, sp);
    bake_meter(ui, *mv, "charge_r", R + "BottomRightLockInstance.RightHandChargeMeterInstance", 99, "ChargeMeter_mc", 0, 199, no_hide, sp);
    // Low magicka / stamina flash (BlinkOnDemandMeter StartBlinking) and the shout warning (FlashShoutMeter) at their
    // brightest frame; the engine replays the clips' alpha curves.
    bake_instance(ui, *mv, "flash_magicka", R + "Magica.MagickaFlashInstance", 5, {}, {}, sp);
    bake_instance(ui, *mv, "flash_stamina", R + "Stamina.StaminaFlashInstance", 7, {}, {}, sp);
    bake_instance(ui, *mv, "shout_warning", R + "CompassShoutMeterHolder.ShoutWarningInstance", 8, {}, {}, sp);
    // Arrow count (ShowArrowCount): icon + "Iron Arrow (24)" right-aligned left of it.
    bake_instance(ui, *mv, "arrow_icon", R + "ArrowInfoInstance.ArrowCountInstance.ArrowInstance", 0, {}, {}, sp);
    bake_text_anchor(*mv, "text_arrows", R + "ArrowInfoInstance.ArrowCountInstance.ArrowNumInstance", sp);
    // Item info under the activate prompt (SetCrosshairTarget aWeight / aCost): grey bar + "WEIGHT 9  VALUE 10".
    bake_instance(ui, *mv, "item_bar", R + "GrayBarInstance", 0, {}, {}, sp);
    bake_text_anchor(*mv, "text_iteminfo", R + "RolloverInfoInstance", sp);
    // Top-left messages (Messages: 'MessageText' clips attached at the MessagesBlock origin, TextFieldClip.tf1).
    {
        SwfMatrix bw;
        u16 bid;
        auto ex = mv->exports.find("MessageText");
        bool done = false;
        if (find_instance(*mv, R + "MessagesBlock", bw, bid, {}) && ex != mv->exports.end())
            for (auto &kv : mv->sprites.at(ex->second).frames[0]) {
                auto tc = mv->sprites.find(kv.second.id);
                if (kv.second.name != "TextFieldClip" || tc == mv->sprites.end()) continue;
                for (auto &k2 : tc->second.frames[0])
                    if (k2.second.name == "tf1") {
                        anchor_from(*mv, "text_message", bw.mul(kv.second.m).mul(k2.second.m), k2.second.id, sp);
                        done = true;
                    }
            }
        if (!done) fprintf(stderr, "osk-hud: text_message: MessageText.TextFieldClip.tf1 not found\n");
    }
    // Skill / level progress (QuestNotification SKILL_LEVEL_UPDATE): meter (LevelUpMeterInstance Full 0 .. Empty 139)
    // at LevelMeterBaseInstance frame 16 (faded in), the "Level Progress" caption and the level number.
    const std::string LM = R + "QuestUpdateBaseInstance.LevelMeterBaseInstance";
    bake_meter(ui, *mv, "level", LM, 16, "LevelUpMeterInstance", 0, 139, {"FlashInstance", "LevelTextBaseInstance"}, sp);
    bake_instance(ui, *mv, "level_label", LM + ".LevelTextBaseInstance", 0, {}, {"levelValue"}, sp);
    bake_text_anchor(*mv, "text_level", LM + ".LevelTextBaseInstance.levelValue", sp);
    // Enemy brackets: the engine picks the BracketsInstance frame from the name width (0 = short .. 99 'longest name').
    for (int k = 0; k < 9; k++)
        bake_instance(ui, *mv, "enemy_brackets_" + std::to_string(k), R + "EnemyHealth_mc.BracketsInstance", (u32)(k * 99 / 8), {},
                      {"RolloverNameInstance"}, sp);
    // Button art (Scaleform external images): PS3 face buttons for prompts.
    for (auto &kv : mv->images) {
        const std::string &n = kv.second.export_name;
        if (n.rfind("PS3_", 0) != 0) continue;
        const SwfBitmap *bm = ui.bitmap(*mv, kv.first);
        if (!bm) continue;
        Placed p;
        p.name = "btn_" + n.substr(0, n.size() - 4);
        // (32 stage pixels high; the Special Edition draws them with twice as many)
        const float k = kScale * 32.f / (float)bm->h;
        int w = std::max(1, (int)std::lround(bm->w * k)), h = std::max(1, (int)std::lround(bm->h * k));
        p.img.w = w;
        p.img.h = h;
        p.img.px.assign((size_t)w * h * 4, 0);
        for (int y = 0; y < h; y++)  // box filter downscale
            for (int x = 0; x < w; x++) {
                float acc[4] = {0, 0, 0, 0}, n2 = 0;
                int sx0 = x * (int)bm->w / w, sx1 = std::max(sx0 + 1, (x + 1) * (int)bm->w / w);
                int sy0 = y * (int)bm->h / h, sy1 = std::max(sy0 + 1, (y + 1) * (int)bm->h / h);
                for (int yy = sy0; yy < sy1; yy++)
                    for (int xx = sx0; xx < sx1; xx++) {
                        const u8 *s = &bm->rgba[((size_t)yy * bm->w + xx) * 4];
                        float a = s[3] / 255.f;
                        for (int c = 0; c < 3; c++) acc[c] += s[c] * a;
                        acc[3] += a;
                        n2++;
                    }
                u8 *o = &p.img.px[((size_t)y * w + x) * 4];
                for (int c = 0; c < 3; c++) o[c] = (u8)(acc[3] > 0 ? acc[c] / acc[3] : 0);
                o[3] = (u8)std::lround(acc[3] / n2 * 255.f);
            }
        sp.push_back(std::move(p));
    }
    // Fonts used by the HUD texts (sizes = stage sizes * 0.75).
    struct FontReq {
        const char *sym;
        float stage_px;
        bool upper_only;
    };
    // 24: objective lines (ObjectiveLine TextFieldInstance). The quest title letters (55 px fields in a clip scaled
    // ~0.56) use the 32 one.
    // T-HUD2: 15 = item info line, bold 24 = its weight / value numbers.
    const FontReq reqs[] = {{"$EverywhereMediumFont", 22, false}, {"$EverywhereMediumFont", 20, false},
                            {"$EverywhereMediumFont", 16, false}, {"$EverywhereFont", 24, false},
                            {"$EverywhereBoldFont", 26, false},   {"$EverywhereMediumFont", 32, false},
                            {"$EverywhereMediumFont", 24, false}, {"$EverywhereMediumFont", 15, false},
                            {"$EverywhereBoldFont", 24, false},   {"$DragonFont", 44.5f, true}};
    std::vector<BakedFont> fonts;
    for (auto &r : reqs) {
        BakedFont bf;
        if (bake_font(ui, r.sym, r.stage_px * kScale, bf, r.upper_only)) fonts.push_back(std::move(bf));
    }
    return write_art(sp, fonts, out_path, preview);
}

// ------------------------------------------------------------------ race menu (T-CHARGEN)
// World matrix, colour transform and id of a named instance path, with per-instance frame overrides (no HUD locks).
bool walk_instance(const SwfMovie &mv, const std::string &path, const std::map<std::string, u32> &frames, SwfMatrix &world,
                   SwfCxform &cx, u16 &id) {
    const SwfSprite *sp = &mv.root;
    SwfMatrix m;
    SwfCxform c;
    size_t start = 0;
    u32 frame = 0;
    for (;;) {
        size_t dot = path.find('.', start);
        std::string part = path.substr(start, dot == std::string::npos ? std::string::npos : dot - start);
        if (!sp || sp->frames.empty()) return false;
        const auto &dl = sp->frames[std::min<size_t>(frame, sp->frames.size() - 1)];
        const SwfPlace *hit = nullptr;
        for (auto &kv : dl)
            if (kv.second.name == part) hit = &kv.second;
        if (!hit) return false;
        m = m.mul(hit->m);
        c = c.mul_with(hit->cx);
        auto f = frames.find(part);
        frame = f == frames.end() ? 0 : f->second;
        if (dot == std::string::npos) {
            world = m;
            cx = c;
            id = hit->id;
            return true;
        }
        auto s = mv.sprites.find(hit->id);
        sp = s == mv.sprites.end() ? nullptr : &s->second;
        start = dot + 1;
    }
}

// Text anchor for edit text `id` placed with `world` (see bake_text_anchor); the colour's alpha includes `alpha`.
void anchor_at(const SwfMovie &mv, const std::string &name, const SwfMatrix &world, u16 id, float alpha,
               std::vector<Placed> &out) {
    auto et = mv.edit_texts.find(id);
    if (et == mv.edit_texts.end()) {
        fprintf(stderr, "osk-hud: racemenu text %s is not an edit text\n", name.c_str());
        return;
    }
    Placed p;
    p.name = name;
    const SwfRect &b = et->second.bounds;
    u8 align = et->second.align;
    if (et->second.text.find("align=\"center\"") != std::string::npos) align = 2;
    else if (et->second.text.find("align=\"right\"") != std::string::npos) align = 1;
    u32 col = et->second.rgba;
    u32 a = (u32)std::lround((float)(col >> 24) * std::min(1.f, std::max(0.f, alpha)));
    col = (col & 0x00FFFFFFu) | (a << 24);
    float ax, ay, bx, by;
    SwfMatrix sm = screen_matrix().mul(world);
    sm.apply(b.xmin, b.ymin, ax, ay);
    sm.apply(b.xmax, b.ymax, bx, by);
    p.x = ax - kMargin;
    p.y = ay - kMargin;
    p.aux[0] = bx - ax;
    p.aux[1] = by - ay;
    p.aux[2] = et->second.height / 20.f * kScale * world.d;  // list entries are not scaled; keep the stage size
    p.aux[3] = align;
    memcpy(&p.fill_x0, &col, 4);
    out.push_back(std::move(p));
}

// Sprite of a named instance (children in `hide` not drawn); aux[3] = the instance's accumulated alpha.
bool rm_sprite(Interface &ui, const SwfMovie &mv, const std::string &name, const std::string &path,
               const std::map<std::string, u32> &frames, const std::vector<std::string> &hide, std::vector<Placed> &out,
               u32 frame = 0) {
    SwfMatrix w;
    SwfCxform cx;
    u16 id;
    if (!walk_instance(mv, path, frames, w, cx, id)) {
        fprintf(stderr, "osk-hud: racemenu %s: %s not found\n", name.c_str(), path.c_str());
        return false;
    }
    SwfDrawOpts opt;
    opt.frame = frame;
    opt.hide = hide;
    Placed p;
    p.name = name;
    if (!render_cropped(ui, mv, id, w, opt, p.img, p.x, p.y)) return false;  // nothing visible (text-only clip)
    p.aux[3] = cx.mul[3];
    out.push_back(std::move(p));
    return true;
}

// A CenteredList's static slots: <prefix>_t<i> (TopHalf.Entry<i>), <prefix>_s (SelectedEntry), <prefix>_b<i>
// (BottomHalf.Entry<i>): the entry art without its text (and slider thumb) + "text_<slot>" anchors. Sliders (wide
// list) also record the thumb's centre x range at value 0 / 1 and centre y in aux[0..2] of the slot sprite.
void rm_list(Interface &ui, const SwfMovie &mv, const std::string &prefix, const std::string &list, int half_count,
             const std::map<std::string, u32> &frames, std::vector<Placed> &out) {
    std::vector<std::pair<std::string, std::string>> slots;
    for (int i = 0; i < half_count; i++) slots.push_back({"t" + std::to_string(i), "TopHalf.Entry" + std::to_string(i)});
    slots.push_back({"s", "SelectedEntry"});
    for (int i = 0; i < half_count; i++) slots.push_back({"b" + std::to_string(i), "BottomHalf.Entry" + std::to_string(i)});
    for (auto &sl : slots) {
        std::string path = list + "." + sl.second, nm = prefix + "_" + sl.first;
        SwfMatrix w;
        SwfCxform cx;
        u16 id;
        if (!walk_instance(mv, path, frames, w, cx, id)) {
            fprintf(stderr, "osk-hud: racemenu slot %s missing\n", path.c_str());
            continue;
        }
        bool have = rm_sprite(ui, mv, nm, path, frames, {"textField", "thumb"}, out);
        if (!have) {  // keep an (empty) slot record so the engine knows the alpha
            Placed p;
            p.name = nm;
            p.aux[3] = cx.mul[3];
            out.push_back(std::move(p));
        }
        Placed &slot = out.back();
        SwfMatrix tw, kw;
        SwfCxform tcx, kcx;
        u16 tid, kid;
        if (walk_instance(mv, path + ".SliderInstance.track", frames, tw, tcx, tid) &&
            walk_instance(mv, path + ".SliderInstance.thumb", frames, kw, kcx, kid)) {
            SwfRect tb, kb;
            swf_bounds(mv, tid, 0, ui, tb);
            swf_bounds(mv, kid, 0, ui, kb);
            float tx0, ty0, tx1, ty1, kx0, ky0, kx1, ky1;
            screen_matrix().mul(tw).apply(tb.xmin, tb.ymin, tx0, ty0);
            screen_matrix().mul(tw).apply(tb.xmax, tb.ymax, tx1, ty1);
            screen_matrix().mul(kw).apply(kb.xmin, kb.ymin, kx0, ky0);
            screen_matrix().mul(kw).apply(kb.xmax, kb.ymax, kx1, ky1);
            float half = (kx1 - kx0) * 0.5f;
            slot.aux[0] = tx0 - kMargin + half;
            slot.aux[1] = tx1 - kMargin - half;
            slot.aux[2] = (ky0 + ky1) * 0.5f - kMargin;
        }
        u16 xid;
        SwfMatrix xw;
        SwfCxform xcx;
        if (walk_instance(mv, path + ".textField", frames, xw, xcx, xid)) anchor_at(mv, "text_" + nm, xw, xid, xcx.mul[3], out);
    }
}

void rm_button(Interface &ui, const SwfMovie &mv, const std::string &exp, std::vector<Placed> &out) {
    auto e = mv.exports.find(exp);
    if (e == mv.exports.end()) {
        fprintf(stderr, "osk-hud: racemenu button %s not exported\n", exp.c_str());
        return;
    }
    Placed p;
    p.name = "btn_" + exp;
    SwfDrawOpts opt;
    if (render_cropped(ui, mv, e->second, SwfMatrix(), opt, p.img, p.x, p.y)) out.push_back(std::move(p));
}

int cmd_bake_racemenu(Interface &ui, const char *out_path, const char *preview) {
    SwfMovie *mv = ui.movie("exported/racesex_menu.gfx");
    if (!mv) return 1;
    const std::string B = "RaceSexMenuBaseInstance.", P = B + "RaceSexPanelsInstance.";
    const std::string C = B + "CagetoryLockBaseInstance.CategoryInstance";
    std::vector<Placed> sp;
    // RaceSexPanels timeline: the narrow (race list) panel is in place between NarrowPanelIn (35) and
    // narrowPanel2Hide (65), the wide (slider) panel between WidePanelIn (87) and widePanel2Hide (117).
    const std::map<std::string, u32> narrow = {{"RaceSexPanelsInstance", 50}}, wide = {{"RaceSexPanelsInstance", 100}};
    rm_sprite(ui, *mv, "rm_cat_bar", C, {}, {"List_mc", "ButtonHintLeftInstance", "ButtonHintRightInstance"}, sp);
    rm_list(ui, *mv, "rm_cat", C + ".List_mc", 7, {}, sp);
    for (const char *h : {"ButtonHintLeftInstance", "ButtonHintRightInstance"}) {
        SwfMatrix w;
        SwfCxform cx;
        u16 id;
        if (walk_instance(*mv, C + "." + h + ".textField", {}, w, cx, id))
            anchor_at(*mv, std::string("text_rm_hint_") + (h[10] == 'L' ? "l" : "r"), w, id, cx.mul[3], sp);
    }
    rm_sprite(ui, *mv, "rm_narrow_bg", P + "PanelTwoNarrowInstance", narrow, {"List_mc"}, sp);
    rm_list(ui, *mv, "rm_nar", P + "PanelTwoNarrowInstance.List_mc", 7, narrow, sp);
    rm_sprite(ui, *mv, "rm_wide_bg", P + "PanelTwoWideInstance", wide, {"List_mc"}, sp);
    rm_list(ui, *mv, "rm_wide", P + "PanelTwoWideInstance.List_mc", 6, wide, sp);
    rm_sprite(ui, *mv, "rm_thumb", P + "PanelTwoWideInstance.List_mc.SelectedEntry.SliderInstance.thumb", wide, {}, sp);
    {
        SwfMatrix w;
        SwfCxform cx;
        u16 id;
        if (walk_instance(*mv, P + "RaceDescriptionInstance.RaceTextInstance", narrow, w, cx, id))
            anchor_at(*mv, "text_rm_desc", w, id, cx.mul[3], sp);
    }
    rm_sprite(ui, *mv, "rm_desc_bg", P + "RaceDescriptionInstance", narrow, {"RaceTextInstance"}, sp);
    rm_sprite(ui, *mv, "rm_bottom_bar", B + "BottomBarInstance", {}, {"ButtonsInstance", "PlayerInfo_mc"}, sp);
    struct A {
        const char *name, *path;
    };
    for (const A &a : {A{"text_rm_btn_x", "BottomBarInstance.ButtonsInstance.XButtonInstance.textField"},
                       A{"text_rm_btn_b", "BottomBarInstance.ButtonsInstance.BackInstance.textField"},
                       A{"text_rm_name", "BottomBarInstance.PlayerInfo_mc.PlayerName"},
                       A{"text_rm_race", "BottomBarInstance.PlayerInfo_mc.PlayerRace"}}) {
        SwfMatrix w;
        SwfCxform cx;
        u16 id;
        if (walk_instance(*mv, B + a.path, {}, w, cx, id)) anchor_at(*mv, a.name, w, id, cx.mul[3], sp);
        else fprintf(stderr, "osk-hud: racemenu %s missing\n", a.path);
    }
    {  // the static "$NAME" / "$RACE" captions (unnamed edit texts in PlayerInfo_mc), left to right
        SwfMatrix w;
        SwfCxform cx;
        u16 id;
        if (walk_instance(*mv, B + "BottomBarInstance.PlayerInfo_mc", {}, w, cx, id)) {
            std::vector<std::pair<float, const SwfPlace *>> caps;
            for (auto &kv : mv->sprites.at(id).frames[0])
                if (kv.second.name.empty() && mv->edit_texts.count(kv.second.id)) caps.push_back({kv.second.m.tx, &kv.second});
            std::sort(caps.begin(), caps.end(), [](auto &a, auto &b) { return a.first < b.first; });
            for (size_t i = 0; i < caps.size() && i < 2; i++)
                anchor_at(*mv, i ? "text_rm_cap_race" : "text_rm_cap_name", w.mul(caps[i].second->m), caps[i].second->id,
                          cx.mul[3], sp);
        }
    }
    for (const char *b : {"PS3_X", "PS3_B", "PS3_A", "PS3_LB", "PS3_RB"}) rm_button(ui, *mv, b, sp);
    // Fonts: every anchor size of $EverywhereMediumFont (the movie's only font) in screen px.
    std::set<int> sizes;
    for (auto &p : sp)
        if (p.name.rfind("text_", 0) == 0) sizes.insert((int)std::lround(p.aux[2] * 2.f));  // half-px buckets
    std::vector<BakedFont> fonts;
    for (int s2 : sizes) {
        BakedFont bf;
        if (bake_font(ui, "$EverywhereMediumFont", s2 * 0.5f, bf)) fonts.push_back(std::move(bf));
    }
    for (auto &p : sp)
        if (p.name.rfind("text_", 0) == 0) {
            u32 c;
            memcpy(&c, &p.fill_x0, 4);
            printf("text %-20s at (%6.1f, %6.1f) %5.1fx%-5.1f font %4.1f px align %.0f colour %08x\n", p.name.c_str(), p.x,
                   p.y, p.aux[0], p.aux[1], p.aux[2], p.aux[3], c);
        }
    return write_art(sp, fonts, out_path, preview);
}

#include "menu_bake.inc"

#include "swf_pak.inc"

#include "letters.inc"
#include "bookpics.inc"

}  // namespace

int main(int argc, char **argv) {
    if (argc < 4) {
        fprintf(stderr,
                "usage: osk-hud actions <data-dir> <movie> (offline AS2 inspection)\n"
                "       osk-hud bake-menus <data-dir> <out menus.osk> [atlas-preview.png]\n"
                "       osk-hud swf <data-dir> <movie> <out.oswf> (runtime menu pak)\n"
                "       osk-hud info <data-dir> <movie>\n"
                "       osk-hud render <data-dir> <movie> <export|id|root> <out.png> [--scale s] [--frame n]\n"
                "               [--bg rrggbb] [--text inst=value] [--child inst=frame] [--hide inst]\n"
                "       osk-hud timeline <data-dir> <movie> <export|id|instance.path>\n"
                "       osk-hud bake <data-dir> <out hud.osk> [atlas-preview.png]\n"
                "       osk-hud letters <data-dir> <out letters.osk> (Chinese, Japanese; 3 = not needed)\n"
                "       osk-hud bookpics <data-dir> <out bookpics.osk> (the pictures in books and notes)\n"
                "       osk-hud bake-racemenu <data-dir> <out racemenu.osk> [atlas-preview.png]\n");
        return 2;
    }
    Interface ui;
    for (int i = 2; i + 1 < argc; i++)
        if (!strcmp(argv[i], "--lang")) {
            ui.lang = argv[i + 1];
            for (int k = i; k + 2 < argc; k++) argv[k] = argv[k + 2];
            argc -= 2;
            break;
        }
    if (argc < 4 || !ui.open(argv[2])) return 1;
    std::string cmd = argv[1];
    if (cmd == "actions") return cmd_actions(ui, argv[3]);
    if (cmd == "info") return cmd_info(ui, argv[3]);
    if (cmd == "render") return cmd_render(ui, argc - 3, argv + 3);
    if (cmd == "timeline" && argc > 4) return cmd_timeline(ui, argv[3], argv[4]);
    if (cmd == "swf" && argc > 4) return cmd_swf(ui, argv[3], argv[4], argc - 5, argv + 5);
    if (cmd == "letters") return cmd_letters(ui, argv[3]);
    if (cmd == "bookpics") return cmd_bookpics(ui, argv[3]);
    if (cmd == "bake") return cmd_bake(ui, argv[3], argc > 4 ? argv[4] : nullptr);
    if (cmd == "bake-menus") return cmd_bake_menus(ui, argv[3], argc > 4 ? argv[4] : nullptr);
    if (cmd == "bake-racemenu") return cmd_bake_racemenu(ui, argv[3], argc > 4 ? argv[4] : nullptr);
    fprintf(stderr, "osk-hud: unknown command %s\n", cmd.c_str());
    return 2;
}
