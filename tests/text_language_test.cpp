// The game's text in every language it was sold in: from the code page of its string tables to UTF-8, to a character and
// its capital in the menus and on the HUD. No game data.
#include "strings_table.h"
#include "text_encoding.h"

#include <osk/utf8.h>

#include <cstdio>
#include <cstring>

static int s_fail;
#define EXPECT(c) do { if (!(c)) s_fail++, std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } while (0)

static std::string upper(const char *s, u32 cap = 256) {
    char b[256];
    osk_utf8_upper(b, cap, s);
    return b;
}
static std::vector<u32> codes(const std::string &s, bool bounded = true) {
    std::vector<u32> out;
    const char *at = s.c_str(), *end = bounded ? at + s.size() : nullptr;
    while (const u32 c = osk_utf8_next(&at, end)) out.push_back(c);
    return out;
}

static std::vector<u8> table(const std::string &text) { // one entry, id 7
    std::vector<u8> t(16);
    const u32 h[4] = {1, (u32)text.size() + 1, 7, 0};
    std::memcpy(t.data(), h, sizeof h);
    t.insert(t.end(), text.begin(), text.end());
    t.push_back(0);
    return t;
}

int main() {
    using namespace oska;
    // code pages
    EXPECT(to_utf8("Fl\xFC" "chtiger Schl\xFCssel", "German") == "Flüchtiger Schlüssel");
    EXPECT(to_utf8("L\x92\xE9p\xE9" "e \x9C\x85", "French") == "L’épée œ…");
    EXPECT(to_utf8("\xA3uk my\x9Cliwski, \xBF\xF3\xB3w", "Polish") == "Łuk myśliwski, żółw");
    EXPECT(to_utf8("Me\xE8 \xF8" "ezn\xEDka", "Czech") == "Meč řezníka");
    EXPECT(to_utf8("\xC6\xE5\xEB\xE5\xE7\xED\xFB\xE9 \xEC\xE5\xF7", "Russian") == "Железный меч");
    EXPECT(to_utf8("鉄の剣", "Japanese") == "鉄の剣");
    EXPECT(to_utf8("Żelazny miecz", "Polish") == "Żelazny miecz"); // a table that is UTF-8 already
    EXPECT(to_utf8("Iron Sword", "Russian") == "Iron Sword");
    { // through the tables, as every converter reads them
        const std::string dir = "/tmp/", f = dir + "OskTextTest_Polish.STRINGS";
        const std::vector<u8> t = table("\xA3uk");
        FILE *o = std::fopen(f.c_str(), "wb");
        EXPECT(o && std::fwrite(t.data(), 1, t.size(), o) == t.size());
        if (o) std::fclose(o);
        osk::esm::StringTables st;
        EXPECT(st.load_for_plugin(dir, "OskTextTest.esm", "Polish") == 1 && st.lookup("OskTextTest.esm", 7) == "Łuk" && st.lang() == "Polish");
        std::remove(f.c_str());
    }
    { // Interface/Translate_RUSSIAN.txt
        std::vector<u8> f = {0xFF, 0xFE};
        for (char16_t c : std::u16string(u"$ITEMS\tПРЕДМЕТЫ\r\n$Empty\r\n$Map\tMappe ä\n$Last\tł")) f.push_back((u8)c), f.push_back((u8)(c >> 8));
        std::map<std::string, std::string> t;
        parse_translate(f, t);
        EXPECT(t.size() == 3 && t["$ITEMS"] == "ПРЕДМЕТЫ" && t["$Map"] == "Mappe ä" && t["$Last"] == "ł");
    }
    // the letters the fonts are baked with
    for (const char *l : {"English", "German", "Polish", "Russian"}) EXPECT(language_has(l, 'a') && language_has(l, 0xE9) && language_has(l, 0x2019) && language_has(l, 0x153));
    EXPECT(language_has("Polish", 0x142) && language_has("czech", 0x159) && !language_has("German", 0x142));
    EXPECT(language_has("Russian", 0x416) && language_has("Russian", 0x451) && !language_has("Polish", 0x416));
    // capitals, as names of places and quests are written on the HUD
    EXPECT(upper("Weißlauf, Flusswald: Gemüsehändler") == "WEIßLAUF, FLUSSWALD: GEMÜSEHÄNDLER");
    EXPECT(upper("Łuk myśliwski, żółw źrebię") == "ŁUK MYŚLIWSKI, ŻÓŁW ŹREBIĘ");
    EXPECT(upper("Meč řezníka, ťuhýk ů") == "MEČ ŘEZNÍKA, ŤUHÝK Ů");
    EXPECT(upper("Железный меч, ёж") == "ЖЕЛЕЗНЫЙ МЕЧ, ЁЖ");
    EXPECT(upper("œuvre ÿ ÷ ×") == "ŒUVRE Ÿ ÷ ×");
    for (u32 c = 1; c < 0x500; c++) EXPECT(osk_upper(osk_upper(c)) == osk_upper(c) && osk_lower(osk_lower(c)) == osk_lower(c));
    for (u32 c : {(u32)'q', 0xE4u, 0x142u, 0x159u, 0x17Cu, 0x434u, 0x451u, 0x165u}) EXPECT(osk_upper(c) != c && osk_lower(osk_upper(c)) == c);
    // a buffer that is too small holds whole characters
    for (u32 cap = 1; cap < 16; cap++) EXPECT(valid_utf8(upper("ÄÖÜäöü", cap)) && upper("ÄÖÜäöü", cap).size() < cap);
    // text cut off in the middle of a character, and text of an older conversion (single bytes)
    EXPECT(codes("a\xC3", false) == std::vector<u32>{'a'} && codes("a\xE2\x80") == std::vector<u32>{'a'});
    EXPECT((codes("Caf\xE9", false) == std::vector<u32>{'C', 'a', 'f', 0xE9}) && codes("Flu\xDF").size() == 4);
    EXPECT((codes("Fl\xFCsse") == std::vector<u32>{'F', 'l', 0xFC, 's', 's', 'e'}));
    EXPECT((codes("\xE9p\xE9" "e\x92s", false) == std::vector<u32>{0xE9, 'p', 0xE9, 'e', 0x2019, 's'}));
    EXPECT((codes("дa鉄") == std::vector<u32>{0x434, 'a', 0x9244}));
    if (!s_fail) std::printf("text in every language: ok\n");
    return s_fail != 0;
}
