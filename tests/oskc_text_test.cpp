// The game's text in the nine languages Skyrim (2011) was sold in (issues #6 / #7): code pages, file names in any case,
// tables that are missing, damaged, inside archives or in another encoding, the menus' words, and the engine's reading of
// what comes out. Every table and archive here is made up; folders have spaces and letters of other languages.
#include "bsa.h"
#include "esm_reader.h"
#include "game_text.h"
#include "strings_table.h"
#include "util.h"

#include <osk/utf8.h>

#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace osk;
using Bytes = std::vector<u8>;

static int g_fail = 0;
#define CHECK(c)                                                             \
    do {                                                                     \
        if (!(c)) {                                                          \
            std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c); \
            g_fail++;                                                        \
        }                                                                    \
    } while (0)

struct Language {
    const char *name, *utf8, *raw;  // a made-up item name, and its bytes in the game's tables
};
static const Language kLanguages[] = {
    {"English", "Traveller\u2019s caf\u00e9 cup", "Traveller\x92s caf\xe9 cup"},
    {"German", "Gro\u00dfer \u00dcbungssch\u00e4del", "Gro\xdf" "er \xdc" "bungssch\xe4" "del"},
    {"French", "C\u0153ur d\u2019\u00c9t\u00e9 \u00e0 No\u00ebl", "C\x9cur d\x92\xc9t\xe9 \xe0 No\xebl"},
    {"Italian", "Cos\u00ec \u00e8 pi\u00f9 gi\u00f9", "Cos\xec \xe8 pi\xf9 gi\xf9"},
    {"Spanish", "\u00bfD\u00f3nde est\u00e1 el ni\u00f1o?", "\xbf" "D\xf3nde est\xe1 el ni\xf1o?"},
    {"Polish", "\u017b\u00f3\u0142ty \u015bwi\u0105teczny d\u017awig \u0179", "\xaf\xf3\xb3ty \x9cwi\xb9teczny d\x9fwig \x8f"},
    {"Czech", "\u017dlu\u0165ou\u010dk\u00fd k\u016f\u0148 \u0158\u011b\u017e", "\x8elu\x9dou\xe8k\xfd k\xf9\xf2 \xd8\xec\x9e"},
    {"Russian", "\u0421\u044a\u0435\u0448\u044c \u0435\u0449\u0451 \u044f\u0431\u043b\u043e\u043a", "\xd1\xfa\xe5\xf8\xfc \xe5\xf9\xb8 \xff\xe1\xeb\xee\xea"},
    {"Japanese", "\u706b\u306e\u30ea\u30f3\u30b4\u3001\u66f8", "\xe7\x81\xab\xe3\x81\xae\xe3\x83\xaa\xe3\x83\xb3\xe3\x82\xb4\xe3\x80\x81\xe6\x9b\xb8"},
};

template <class T> static void put(Bytes &b, T v) {
    const u8 *p = (const u8 *)&v;
    b.insert(b.end(), p, p + sizeof v);
}
static void put(Bytes &b, const std::string &s) { b.insert(b.end(), s.begin(), s.end()); }

static std::string lower(std::string s) {
    for (auto &c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

static Bytes table(const std::vector<std::pair<u32, std::string>> &strings, bool prefixed) {
    Bytes data, b;
    put(b, (u32)strings.size());
    put(b, (u32)0);
    for (auto &s : strings) {
        put(b, s.first);
        put(b, (u32)data.size());
        if (prefixed) put(data, (u32)(s.second.size() + 1));
        put(data, s.second);
        data.push_back(0);
    }
    const u32 n = (u32)data.size();
    std::memcpy(b.data() + 4, &n, 4);
    b.insert(b.end(), data.begin(), data.end());
    return b;
}

// BSA v104, one folder, stored
static Bytes archive(const std::string &folder, const std::vector<std::pair<std::string, Bytes>> &files) {
    std::string names;
    for (auto &f : files) names += f.first + '\0';
    Bytes b;
    put(b, std::string("BSA\0", 4));
    for (u32 v : {104u, 36u, 3u, 1u, (u32)files.size(), (u32)folder.size() + 1, (u32)names.size(), 0u}) put(b, v);
    put(b, (u64)0);
    put(b, (u32)files.size());
    put(b, (u32)(b.size() + 4 + names.size()));
    b.push_back((u8)(folder.size() + 1));
    put(b, folder);
    b.push_back(0);
    u32 at = (u32)(b.size() + files.size() * 16 + names.size());
    std::vector<std::pair<u64, size_t>> order;
    for (size_t i = 0; i < files.size(); i++) {
        put(b, (u64)(i + 1));
        put(b, (u32)files[i].second.size());
        put(b, at);
        at += (u32)files[i].second.size();
    }
    put(b, names);
    for (auto &f : files) b.insert(b.end(), f.second.begin(), f.second.end());
    return b;
}
static void write(const fs::path &p, const Bytes &b) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary).write((const char *)b.data(), (std::streamsize)b.size());
}
static Bytes utf16(const std::string &s, bool big, bool mark) {
    Bytes b;
    auto unit = [&](u32 c) { b.push_back((u8)(big ? c >> 8 : c)), b.push_back((u8)(big ? c : c >> 8)); };
    if (mark) unit(0xFEFF);
    u32 c;
    for (size_t i = 0; i < s.size() && text::next_utf8(s, i, c);) unit(c);
    return b;
}

static void test_languages(const fs::path &root) {
    for (const Language &l : kLanguages) {
        // names as the different editions write them
        for (int spelling = 0; spelling < 3; spelling++) {
            const fs::path data = root / (std::string(l.name) + std::to_string(spelling)) / "Data";
            std::string name = std::string("Skyrim_") + l.name, ext = "STRINGS", folder = "Strings";
            if (spelling == 1) name = lower(name), ext = "strings", folder = "strings";
            if (spelling == 2) for (auto &c : name) c = (char)std::toupper((unsigned char)c);
            write(data / folder / (name + "." + ext), table({{1, l.raw}, {2, "Plain"}, {3, ""}}, false));
            write(data / folder / (name + (spelling == 1 ? ".dlstrings" : ".DLSTRINGS")), table({{4, std::string(l.raw) + "\r\n" + l.raw}}, true));
            write(data / folder / (name + (spelling == 1 ? ".ilstrings" : ".ILSTRINGS")), table({{5, l.raw}}, true));
            esm::StringTables st;
            CHECK(st.load_for_plugin(data.string() + "/Strings", "Skyrim.esm", spelling == 1 ? lower(l.name) : l.name) == 3);
            CHECK(st.lookup("skyrim.ESM", 1) == l.utf8);
            CHECK(st.lookup("Skyrim.esm", 2) == "Plain");
            CHECK(st.lookup("Skyrim.esm", 4) == std::string(l.utf8) + "\r\n" + l.utf8);
            CHECK(st.lookup("Skyrim.esm", 5) == l.utf8);
            CHECK(st.inline_text((const u8 *)l.raw, std::strlen(l.raw) + 1) == l.utf8);
            // every character the texts use is asked of the fonts
            const std::set<u32> chars = text::charset(data.string(), l.name);
            const std::string s = l.utf8;
            u32 c;
            for (size_t i = 0; i < s.size() && text::next_utf8(s, i, c);) CHECK(c < 0x80 || chars.count(c));
        }
    }
}

static void test_missing_and_odd_tables(const fs::path &root) {
    // only inside the interface archive, as its lower-case names have it
    const fs::path a = root / "archived" / "Data";
    write(a / "skyrim - interface.bsa", archive("strings", {{"skyrim_german.dlstrings", table({{7, "K\xe4se"}}, true)},
                                                            {"skyrim_german.strings", table({{6, "T\xfcr"}}, false)}}));
    esm::StringTables st;
    CHECK(st.load_for_plugin(a.string() + "/Strings", "Skyrim.esm", "German") == 2);
    CHECK(st.lookup("Skyrim.esm", 6) == "T\u00fcr" && st.lookup("Skyrim.esm", 7) == "K\u00e4se");
    // a plugin without a translation keeps its English texts; so does a table that is cut off
    const fs::path b = root / "half" / "Data";
    Bytes cut = table({{1, "Pr\xf3" "ba"}}, false);
    cut.resize(cut.size() - 4);
    write(b / "Strings" / "Skyrim_Polish.STRINGS", table({{1, "\xafuk"}}, false));
    write(b / "Strings" / "Update_English.STRINGS", table({{1, "Caf\xe9"}}, false));
    write(b / "Strings" / "Dragonborn_Polish.STRINGS", cut);
    esm::StringTables p;
    CHECK(p.load_for_plugin(b.string() + "/Strings", "Skyrim.esm", "Polish") == 1);
    CHECK(p.load_for_plugin(b.string() + "/Strings", "Update.esm", "Polish") == 0);
    CHECK(p.load_for_plugin(b.string() + "/Strings", "Dragonborn.esm", "Polish") == 0);
    CHECK(p.lookup("Skyrim.esm", 1) == "\u017buk" && p.lookup("Update.esm", 1) == "Caf\u00e9");
    std::string none;
    CHECK(!p.find("Dragonborn.esm", 1, none));
    // a translation saved as UTF-8 (made for a later edition), and one word that only looks like it
    std::vector<std::pair<u32, std::string>> u8s, cp;
    for (u32 i = 0; i < 30; i++) u8s.push_back({i, "\u015awi\u0119to " + std::to_string(i)}), cp.push_back({i, "\x8cwi\xeato"});
    cp.push_back({90, "\xd0\xa3"});  // two letters of a Russian word that are valid UTF-8 together
    esm::StringTables u;
    CHECK(u.add_table("a.esm", table(u8s, false).data(), table(u8s, false).size(), 0, text::Encoding::Cp1250));
    CHECK(u.lookup("a.esm", 3) == "\u015awi\u0119to 3");
    const Bytes ct = table(cp, false);
    CHECK(u.add_table("b.esm", ct.data(), ct.size(), 0, text::Encoding::Cp1251));
    CHECK(u.lookup("b.esm", 90) == "\u0420\u0408");
    // the French books: UTF-8 pieces between code page bytes
    CHECK(text::to_utf8("d\xc3\xa9j\xe0 vu \x85", text::Encoding::Cp1252) == "d\u00e9j\u00e0 vu \u2026");
}

static void test_menu_words(const fs::path &root) {
    const fs::path d = root / "words" / "Data";
    const std::string de = "$BACK\tZur\u00fcck\r\n$EMPTY\t\r\n$TWO\tA\tB\r\nnot a key\r\n$LAST\tEnde";
    write(d / "interface" / "translate_german.txt", utf16(de, false, true));
    write(d / "Skyrim - Interface.bsa", archive("interface", {{"translate_english.txt", utf16("$BACK\tBack\r\n$ONLY\tOnly here\r\n", false, true)}}));
    std::string note;
    auto t = text::load_translate(d.string(), "GERMAN", &note);
    CHECK(t["$BACK"] == "Zur\u00fcck" && t["$LAST"] == "Ende" && t["$ONLY"] == "Only here" && note.empty());
    t = text::load_translate(d.string(), "Czech", &note);
    CHECK(t["$BACK"] == "Back" && !note.empty());
    const std::string ru = "$YES\t\u0414\u0430\r\n$NO\t\u041d\u0435\u0442";
    for (int big = 0; big < 2; big++)
        for (int mark = 0; mark < 2; mark++) CHECK(text::parse_translate(utf16(ru, big, mark), text::Encoding::Cp1251)["$NO"] == "\u041d\u0435\u0442");
    CHECK(text::parse_translate(Bytes(ru.begin(), ru.end()), text::Encoding::Cp1251)["$YES"] == "\u0414\u0430");
}

static void test_archives(const fs::path &root) {
    const fs::path d = root / "voices" / "Data";
    auto one = [](const char *what) { return archive("sound", {{"a.fuz", Bytes(what, what + std::strlen(what))}}); };
    auto heard = [&](const std::string &lang) {
        oska::BsaSet set;
        std::string err;
        Bytes b;
        if (!set.open_data_dir(d.string(), {"Voices"}, &err, {"Voices2", "VoicesExtra"}, lang) || !set.extract("sound/a.fuz", b, &err)) return std::string("-");
        return std::string(b.begin(), b.end());
    };
    write(d / "SKYRIM - VOICES.BSA", one("first"));
    CHECK(heard("Spanish") == "first");
    write(d / "Skyrim - voices2.bsa", one("second"));
    CHECK(heard("Spanish") == "second");
    write(d / "skyrim - Voices_ES0.bsa", one("spanish"));
    CHECK(heard("Spanish") == "spanish" && heard("Polish") == "second");
}

static void test_engine_reading() {
    // names cut in the middle of a character, stray bytes
    const char cut[] = "\u0416\u0435\xd0", *s = cut;
    const char *end = cut + sizeof cut - 1;
    CHECK(osk_utf8_next(&s, end) == 0x416 && osk_utf8_next(&s, end) == 0x435 && osk_utf8_next(&s, end) == 0 && s == end);
    s = "\xff\x80" "A\xe3\x81";
    CHECK(osk_utf8_next(&s, s + 5) == 'A');
    // both cases of every alphabet, in place: the same length
    for (const Language &l : kLanguages)
        for (u32 c : text::alphabet(l.name)) {
            const u32 up = osk_utf8_upper(c), low = osk_utf8_lower(c);
            char a[4], b[4];
            CHECK(osk_utf8_upper(low) == up && osk_utf8_lower(up) == low);
            CHECK(c == 0x178 || osk_utf8_put(a, up) == osk_utf8_put(b, low));
        }
    CHECK(osk_utf8_upper(0xDF) == 0xDF && osk_utf8_upper(0xF7) == 0xF7 && osk_utf8_lower(0xD7) == 0xD7);
    CHECK(osk_utf8_upper(0x142) == 0x141 && osk_utf8_upper(0x17A) == 0x179 && osk_utf8_upper(0x148) == 0x147 && osk_utf8_upper(0x451) == 0x401);
    CHECK(osk_utf8_breaks_before(0x706B) && !osk_utf8_breaks_before(0x3001) && !osk_utf8_breaks_before('a'));
    // what stands in for a letter no font has
    CHECK(text::plain_form(0x17B) == 'Z' && text::plain_form(0x11B) == 'e' && text::plain_form(0x2019) == '\'' && !text::plain_form(0x416));
}

int main() {
    const fs::path root = fs::temp_directory_path() / fs::u8path("osk text \u017b\u00f3\u0142\u0107 \u0418\u0433\u0440\u044b \u904a\u3073");
    fs::remove_all(root);
    test_languages(root);
    test_missing_and_odd_tables(root);
    test_menu_words(root);
    test_archives(root);
    test_engine_reading();
    fs::remove_all(root);
    std::printf("oskc_text_test: %s\n", g_fail ? "FAILED" : "ok");
    return g_fail ? 1 : 0;
}
