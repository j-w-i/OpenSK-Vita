// Menus and HUD in the game's languages (issues #6 / #7): fonts baked with the letters a language needs, wherever the
// game's fonts have them, and the engine showing them in the HUD, in a menu movie and in the race menu's name entry.
// Fonts of squares, texts of our own.
#define SwfImage EngineSwfImage  // the converter has one too
extern "C" {
#include "hud/hud_view.h"
#include "swf/swf.h"
}
#undef SwfImage
#define main osk_hud_tool_main
#include "../tools/oskc/main_hud.cpp"
#undef main

#include <filesystem>

static int g_fail = 0;
#define EXPECT(c)                                                            \
    do {                                                                     \
        if (!(c)) {                                                          \
            std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c); \
            g_fail++;                                                        \
        }                                                                    \
    } while (0)

static SwfFont font_of(u16 id, const char *name, const std::vector<std::pair<int, int>> &ranges, float width) {
    SwfFont f;
    f.id = id, f.name = f.full_name = name, f.ascent = 800, f.descent = 200;
    for (auto &r : ranges)
        for (int c = r.first; c <= r.second; c++) {
            SwfGlyph g;
            g.code = (u16)c, g.advance = width;
            if (c != ' ')
                g.edges = {{0, 0, 150, 0, 300, 0, false, -1, 0, -1}, {300, 0, 300, -350, 300, -700, false, -1, 0, -1},
                           {300, -700, 150, -700, 0, -700, false, -1, 0, -1}, {0, -700, 0, -350, 0, 0, false, -1, 0, -1}};
            f.glyphs.push_back(g);
        }
    return f;
}
// The menus' font (western letters), another one of the game's with Cyrillic, kana and two kanji, and a rune font.
static void fonts(Interface &ui, const char *lang, const std::string &text) {
    auto lib = std::make_unique<SwfMovie>();
    lib->fonts[1] = font_of(1, "Menu test", {{32, 126}, {0xA1, 0xFF}}, 400);
    lib->fonts[2] = font_of(2, "Other test", {{0x401, 0x401}, {0x410, 0x451}, {0x3041, 0x30FE}, {0x3001, 0x3001}, {0x66F8, 0x66F8}, {0x706B, 0x706B}}, 1000);
    lib->fonts[3] = font_of(3, "Rune test", {{65, 90}}, 500);
    ui.fontlibs.push_back("fixture.swf");
    for (const char *n : {"$EverywhereFont", "$EverywhereMediumFont", "$EverywhereBoldFont"}) ui.font_map[n] = {"Menu test", false};
    ui.font_map["$DaedricFont"] = {"Rune test", false};
    ui.movies["interface/fixture.swf"] = std::move(lib);
    ui.lang = lang;
    u32 c;
    for (size_t i = 0; i < text.size() && osk::text::next_utf8(text, i, c);)
        if (c > 0x7F) ui.chars.insert(c);
}
static std::vector<u8> file(const std::string &path) {
    std::ifstream f(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), {}};
}
static int letters(const std::string &text) {  // that leave a mark
    int n = 0;
    u32 c;
    for (size_t i = 0; i < text.size() && osk::text::next_utf8(text, i, c);) n += c != ' ';
    return n;
}

struct Case {
    const char *lang, *text;
};
static const Case kCases[] = {
    {"English", "Caf\u00e9 cup"},
    {"German", "\u00dcbungssch\u00e4del"},
    {"Polish", "\u017b\u00f3\u0142ty d\u017awig"},                    // no font has them: letters without the accent
    {"Czech", "\u017dlu\u0165ou\u010dk\u00fd k\u016f\u0148"},
    {"Russian", "\u0421\u044a\u0435\u0448\u044c \u0435\u0449\u0451"},  // the menus' font lacks them, another has them
    {"Japanese", "\u706b\u306e\u30ea\u30f3\u30b4\u3001\u66f8"},
};

static void test_hud(const std::string &dir) {
    for (const Case &c : kCases) {
        Interface ui;
        fonts(ui, c.lang, c.text);
        std::vector<Placed> sprites(1);
        sprites[0].name = "dot", sprites[0].img.w = sprites[0].img.h = 4, sprites[0].img.px.assign(64, 255);
        std::vector<BakedFont> baked;
        for (float px : {14.f, 18.f, 30.f}) {
            BakedFont b;
            EXPECT(bake_font(ui, "$EverywhereMediumFont", px, b));
            baked.push_back(std::move(b));
        }
        BakedFont runes;
        EXPECT(bake_font(ui, "$DaedricFont", 18, runes) && runes.glyphs.size() == 26);  // stays a rune font
        const std::string path = dir + c.lang + ".osk";
        EXPECT(write_art(sprites, baked, path.c_str(), nullptr) == 0);
        const std::vector<u8> art = file(path);
        OskHudView v;
        EXPECT(osk_hud_view_init(&v, art.data(), (u32)art.size(), 0) == 0);
        if (!v.hdr) continue;
        u32 code;
        const std::string text = c.text;
        for (size_t i = 0; i < text.size() && osk::text::next_utf8(text, i, code);) EXPECT(osk_hud_view_has(&v, code));
        static OskHudList list;
        float width[3];
        for (int i = 0; i < 3; i++) {
            const float px[3] = {14, 18, 30};
            list.quad_count = 0;
            osk_hud_view_text(&v, &list, px[i], 0, 0, 900, 0, 0xFFFFFFFF, c.text);
            EXPECT((int)list.quad_count == letters(text));
            width[i] = osk_hud_view_text_width(&v, px[i], c.text);
        }
        EXPECT(width[0] > 0 && std::fabs(width[2] / width[0] - 30.f / 14.f) < 0.12f);  // kanji scale with the text
    }
}

static int s_glyphs;
static void test_movie(const std::string &dir) {
    for (const Case &c : kCases) {
        Interface ui;
        fonts(ui, c.lang, c.text);
        ui.translate["$WORD"] = c.text;
        auto m = std::make_unique<SwfMovie>();
        m->stage = {0, 1280 * 20, 0, 720 * 20}, m->fps = 30;
        SwfEditText t;
        t.id = 1, t.bounds = {0, 900 * 20, 0, 60 * 20}, t.height = 24 * 20, t.font_class = "$EverywhereMediumFont", t.text = "$WORD";
        m->edit_texts[1] = t;
        SwfPlace p;
        p.id = 1, p.name = "word", p.depth = 1;
        m->root.frames.resize(1), m->root.frames[0][1] = p;
        ui.movies["interface/words.swf"] = std::move(m);
        const std::string path = dir + c.lang + ".oswf";
        EXPECT(cmd_swf(ui, "words.swf", path.c_str(), 0, nullptr) == 0);
        const std::vector<u8> pak = file(path);
        SwfPlayer *player = swf_open(pak.data(), (u32)pak.size(), nullptr, nullptr);
        EXPECT(player != nullptr);
        if (!player) continue;
        swf_advance(player, 0.1f);
        s_glyphs = 0;
        swf_draw(player, [](void *, const SwfQuad *q) { s_glyphs += q->img >= 0; }, nullptr);
        EXPECT(s_glyphs == letters(c.text));
        if (s_glyphs != letters(c.text)) std::fprintf(stderr, "  %s: %d of %d letters\n", c.lang, s_glyphs, letters(c.text));
        swf_close(player);
    }
}

int main() {
    const std::filesystem::path root = std::filesystem::temp_directory_path() / "osk menu language";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);
    test_hud(root.string() + "/");
    test_movie(root.string() + "/");
    std::filesystem::remove_all(root);
    std::printf("menu_language_test: %s\n", g_fail ? "FAILED" : "ok");
    return g_fail ? 1 : 0;
}
