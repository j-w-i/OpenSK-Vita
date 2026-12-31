// Signs, books and maps in the player's language: a translation brings its own textures (and at times models) in an archive named
// for the language, in one the settings name, or as loose files. Each overrides Bethesda's, as in the game, and nothing else of a
// mod does. Made-up archives only.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "bsa.h"

using namespace oska;
namespace fs = std::filesystem;

static int g_failures;
#define CHECK(x) do { if (!(x)) std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x), g_failures++; } while (0)

using Bytes = std::vector<u8>;
static const std::string ROADS = "textures/clutter/signage/roadsigns/roadsignscities01.dds", INN = "textures/clutter/signage/inns/signfrozenhearth01.dds",
                         WALL = "textures/dungeons/dragonrunealphabet.dds", SKIN = "textures/actors/character/male/malebody_1.dds",
                         SIGN = "meshes/clutter/signage/roadsigns/roadsignriften01.nif";

static Bytes dds(char mark, const char *cc = "DXT1") {
    Bytes b(136, 0);
    std::memcpy(b.data(), "DDS ", 4), std::memcpy(b.data() + 84, cc, 4), b[128] = (u8)mark;
    return b;
}
static Bytes nif(char mark, u8 stream) { // stream: 83 = Skyrim (2011), 100 = Special Edition
    const std::string h = "Gamebryo File Format, Version 20.2.0.7\n";
    Bytes b(h.begin(), h.end());
    const u8 rest[] = {7, 0, 2, 20, 1, 12, 0, 0, 0, 1, 0, 0, 0, stream, 0, 0, 0};
    b.insert(b.end(), rest, rest + sizeof rest);
    b.resize(136, 0), b[128] = (u8)mark;
    return b;
}
static void write(const fs::path &p, const Bytes &b) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary).write((const char *)b.data(), (std::streamsize)b.size());
}
// A BSA (version 104) with one folder a file, nothing compressed.
static void archive(const fs::path &p, const std::vector<std::pair<std::string, Bytes>> &files) {
    Bytes o;
    auto w32 = [&](u32 v) { for (int k = 0; k < 4; k++) o.push_back((u8)(v >> 8 * k)); };
    auto w64 = [&](u64 v) { w32((u32)v), w32((u32)(v >> 32)); };
    u32 dirs = 0, names = 0;
    std::vector<std::pair<std::string, std::string>> parts;
    for (auto &f : files) {
        const size_t s = f.first.rfind('/');
        parts.push_back({f.first.substr(0, s), f.first.substr(s + 1)});
        dirs += (u32)s + 1, names += (u32)parts.back().second.size() + 1;
    }
    const u32 n = (u32)files.size();
    w32(OSK_FOURCC('B', 'S', 'A', 0)), w32(104), w32(36), w32(3), w32(n), w32(n), w32(dirs), w32(names), w32(0);
    u32 at = 36 + 16 * n, data = at + dirs + n + 16 * n + names;
    for (auto &d : parts) w64(0), w32(1), w32(at + names), at += 1 + (u32)d.first.size() + 1 + 16;
    for (u32 i = 0; i < n; i++) {
        o.push_back((u8)(parts[i].first.size() + 1));
        for (char c : parts[i].first) o.push_back(c == '/' ? '\\' : (u8)c);
        o.push_back(0), w64(0), w32((u32)files[i].second.size()), w32(data), data += (u32)files[i].second.size();
    }
    for (auto &d : parts) o.insert(o.end(), d.second.begin(), d.second.end()), o.push_back(0);
    for (auto &f : files) o.insert(o.end(), f.second.begin(), f.second.end());
    write(p, o);
}
static char got(const fs::path &data, const std::string &path, const std::string &lang = "") {
    BsaSet s;
    std::string err;
    Bytes b;
    if (!s.open_data_dir(data.string(), {"Meshes", "Textures"}, &err, {}, lang) || !s.extract(path, b, &err) || b.size() < 129) return std::fprintf(stderr, "%s\n", err.c_str()), '?';
    return (char)b[128];
}

int main() {
    const fs::path root = fs::temp_directory_path() / ("osk_writing_" + std::to_string(std::rand()) + std::to_string((unsigned long long)(uintptr_t)&g_failures));
    fs::remove_all(root);
    auto fresh = [&](const std::string &name) {
        const fs::path d = root / name / "Data";
        archive(d / "Skyrim - Textures.bsa", {{ROADS, dds('e')}, {INN, dds('e')}, {WALL, dds('e')}, {SKIN, dds('e')}});
        archive(d / "Skyrim - Meshes.bsa", {{SIGN, nif('e', 83)}});
        archive(d / "Update.bsa", {{INN, dds('u')}});
        return d;
    };
    const fs::path plain = fresh("plain");
    CHECK(got(plain, ROADS) == 'e' && got(plain, INN) == 'u' && got(plain, SIGN) == 'e');

    // loose files, in whatever case they were unpacked
    const fs::path loose = fresh("loose");
    write(loose / "Textures/Clutter/Signage/RoadSigns/RoadSignsCities01.DDS", dds('c'));
    write(loose / "textures/clutter/signage/inns/signfrozenhearth01.dds", dds('c'));
    write(loose / "textures/dungeons/DragonRuneAlphabet.dds", dds('c'));
    write(loose / "textures/actors/character/male/malebody_1.dds", dds('c')); // a body mod: its model stays out, so does its skin
    write(loose / "Meshes/Clutter/Signage/RoadSigns/RoadSignRiften01.nif", nif('c', 83));
    CHECK(got(loose, ROADS) == 'c' && got(loose, INN) == 'c' && got(loose, WALL) == 'c' && got(loose, SIGN) == 'c');
    CHECK(got(loose, SKIN) == 'e');

    // files of the Special Edition, or broken ones, leave the archive's
    const fs::path wrong = fresh("wrong");
    write(wrong / "textures/clutter/signage/roadsigns/roadsignscities01.dds", dds('s', "DX10"));
    write(wrong / "textures/dungeons/dragonrunealphabet.dds", Bytes(3, 'x'));
    write(wrong / "meshes/clutter/signage/roadsigns/roadsignriften01.nif", nif('s', 100));
    CHECK(got(wrong, ROADS) == 'e' && got(wrong, WALL) == 'e' && got(wrong, SIGN) == 'e');

    // an archive of the language, for every language the game was sold in; not when another is chosen
    for (const char *l : {"English", "German", "French", "Italian", "Spanish", "Polish", "Czech", "Russian", "Japanese", "Chinese"}) {
        const fs::path d = fresh(l);
        archive(d / (std::string("Skyrim - Textures_") + l + ".bsa"), {{ROADS, dds('l')}});
        CHECK(got(d, ROADS, l) == 'l' && got(d, WALL, l) == 'e');
        CHECK(got(d, ROADS, !std::strcmp(l, "German") ? "French" : "German") == 'e');
#ifndef _WIN32
        ::setenv("OSK_LANG", l, 1); // how the conversion tells the converters that do not ask
        CHECK(got(d, ROADS) == 'l');
        ::unsetenv("OSK_LANG");
#endif
    }
    const fs::path code = fresh("code");
    archive(code / "Skyrim - Textures_cn0.bsa", {{ROADS, dds('l')}});
    CHECK(got(code, ROADS, "Chinese") == 'l');

    // archives the settings name: over Bethesda's and Update.bsa, in their order; what is commented out or gone is not read
    const fs::path ini = fresh("ini");
    archive(ini / "Hanhua.bsa", {{ROADS, dds('1')}, {INN, dds('1')}, {SKIN, dds('1')}});
    archive(ini / "Skyrim - Signs2.bsa", {{INN, dds('2')}});
    archive(ini / "Off.bsa", {{WALL, dds('3')}});
    const std::string text = "[Archive]\r\nsResourceArchiveList=Skyrim - Misc.bsa, Skyrim - Textures.bsa\r\n;sResourceArchiveList2=Off.bsa\r\n"
                             "sResourceArchiveList2 = Skyrim - Voices.bsa, hanhua.bsa , Skyrim - Signs2.bsa, Gone.bsa\r\n";
    write(ini / "../Skyrim_default.ini", Bytes(text.begin(), text.end()));
    CHECK(settings_archives(ini.string()).size() == 2);
    CHECK(got(ini, ROADS) == '1' && got(ini, INN) == '2' && got(ini, WALL) == 'e' && got(ini, SKIN) == 'e');
    write(ini / "textures/clutter/signage/inns/signfrozenhearth01.dds", dds('c')); // loose ones win over all
    CHECK(got(ini, INN) == 'c');

    for (const char *p : {"textures/architecture/markarth/mrksigngengoods01.dds", "textures\\Clutter\\SignCandleHearthInn01.dds", "textures/clutter/books/note01_n.dds",
                          "textures/interface/books/dunriverwoodtreasmap.png", "meshes/clutter/civilwar/civilwarmap01.nif", "textures/architecture/solitude/sgravestone01.dds"})
        CHECK(carries_writing(p));
    for (const char *p : {"textures/clutter/rugdesign01.dds", "textures/armor/iron/cuirass.dds", "meshes/actors/dragon/dragonwordwallidle.nif", "sound/fx/sign.wav",
                          "textures/landscape/mountains/mountainslab01.dds", "textures/architecture/windhelm/whwindowmaps.dds"})
        CHECK(!carries_writing(p));
    fs::remove_all(root);
    if (g_failures) return std::fprintf(stderr, "%d failures\n", g_failures), 1;
    std::printf("oskc_writing_test OK\n");
    return 0;
}
