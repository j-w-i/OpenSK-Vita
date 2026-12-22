// osk-soundscape converter pieces: CTDA GetCurrentTime flattening and the havok material table.
#include "soundscape_convert.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <string>
#include <vector>

#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c); std::exit(1); } } while (0)

static osk::esm::Subrecord ctda(u8 *buf, u8 op, f32 value, u16 fn) {
    std::memset(buf, 0, 32);
    buf[0] = op;
    std::memcpy(buf + 4, &value, 4);
    std::memcpy(buf + 8, &fn, 2);
    return {osk::esm::tag("CTDA"), buf, 32};
}

static bool at(u64 m, f32 hour) { return (m & osk_ssc_hour_bit(hour)) != 0; }

// ---------------- where a place's music comes from, and that every world's cells are there (synthetic plugin) ----------------
using Bytes = std::vector<u8>;
static void put(Bytes &b, const void *p, size_t n) { b.insert(b.end(), (const u8 *)p, (const u8 *)p + n); }
static Bytes words(std::initializer_list<u32> w) { Bytes b; for (u32 v : w) put(b, &v, 4); return b; }
static Bytes text(const char *t) { return Bytes(t, t + std::strlen(t) + 1); }
static Bytes cat(std::initializer_list<Bytes> parts) { Bytes o; for (auto &p : parts) o.insert(o.end(), p.begin(), p.end()); return o; }
static Bytes sub(const char *t, const Bytes &d) { Bytes b; const u16 n = (u16)d.size(); put(b, t, 4); put(b, &n, 2); return cat({b, d}); }
static Bytes record(const char *t, u32 flags, u32 form, const Bytes &d) { Bytes b; put(b, t, 4); return cat({b, words({(u32)d.size(), flags, form, 0, 40}), d}); }
static Bytes group(u32 label, u32 type, const Bytes &d) { Bytes b; put(b, "GRUP", 4); return cat({b, words({(u32)d.size() + 24, label, type, 0, 0}), d}); }
static Bytes top(const char *t, const Bytes &d) { u32 l; std::memcpy(&l, t, 4); return group(l, 0, d); }
static Bytes cell(u32 form, s32 x, s32 y, const Bytes &more, u32 flags = 0) { return record("CELL", flags, form, cat({sub("XCLC", words({(u32)x, (u32)y, 0})), more})); }
static Bytes world(u32 form, const Bytes &fields, const Bytes &persistent, const Bytes &cells) {
    return cat({record("WRLD", 0, form, fields), group(form, 1, cat({persistent, group(0, 4, group(0, 5, cells))}))});
}

static void test_places() {
    enum { M_CELL = 0x810, M_LOC, M_REGION, M_WORLD, M_NONE, L_CHILD = 0x820, L_PARENT, G_MUSIC = 0x830, G_PLAIN, W_A = 0x840, W_B, W_C };
    auto musc = [](u32 f, const char *n) { return record("MUSC", 0, f, sub("EDID", text(n))); };
    Bytes snd = {7, 0, 0, 0, 0, 50, 0, 0}; // RDAT: sound data, priority 50
    const Bytes rdsa = sub("RDSA", words({0x999, 0xF, 0}));
    const Bytes esm = cat({
        record("TES4", 1, 0, sub("HEDR", words({0, 0, 0}))),
        top("MUSC", cat({musc(M_CELL, "MUSCell"), musc(M_LOC, "MUSLoc"), musc(M_REGION, "MUSRegion"), musc(M_WORLD, "MUSWorld"), musc(M_NONE, "_NONE")})),
        top("LCTN", cat({record("LCTN", 0, L_CHILD, sub("PNAM", words({L_PARENT}))), record("LCTN", 0, L_PARENT, sub("NAM1", words({M_LOC})))})),
        top("REGN", cat({record("REGN", 0, G_MUSIC, cat({sub("WNAM", words({W_A})), sub("RDAT", snd), sub("RDMO", words({M_REGION})), rdsa})),
                         record("REGN", 0, G_PLAIN, cat({sub("WNAM", words({W_A})), sub("RDAT", snd), rdsa}))})),
        top("WRLD", cat({
            world(W_A, sub("ZNAM", words({M_WORLD})), cell(0x900, 0, 0, sub("XCLR", words({G_MUSIC})), 0x400),
                  cat({cell(0x901, 1, 1, cat({sub("XCMO", words({M_CELL})), sub("XLCN", words({L_CHILD})), sub("XCLR", words({G_MUSIC}))})),
                       cell(0x902, 2, 1, cat({sub("XLCN", words({L_CHILD})), sub("XCLR", words({G_MUSIC}))})),
                       cell(0x903, 3, 1, sub("XCLR", words({G_PLAIN, G_MUSIC}))), cell(0x904, 4, 1, sub("XCLR", words({G_PLAIN}))),
                       cell(0x905, 5, 1, {}), cell(0x906, 0, 0, {})})),
            world(W_B, sub("ZNAM", words({M_NONE})), {},
                  cat({cell(0x911, 100, -50, sub("XCLR", words({G_PLAIN}))), cell(0x912, 101, -50, {})})),
            world(W_C, sub("ZNAM", words({M_WORLD})), {}, cat({cell(0x921, 1, 1, {}), cell(0x922, 2, 1, {}), cell(0x923, 3, 1, {})}))}))});
    osk::esm::LoadOrder lo;
    lo.add_bytes("Test.esm", esm);
    std::string err;
    CHECK(lo.build(&err));
    ossc::Options opt;
    const std::vector<u8> t = ossc::build(lo, opt, nullptr);
    u32 n = 0, nt = 0, nw = 0;
    const auto *c = (const OskSscCell *)osk_ssc_section(t.data(), OSK_SSC_SEC_CELLS, &n);
    const auto *m = (const OskSscMusicType *)osk_ssc_section(t.data(), OSK_SSC_SEC_MUSIC_TYPES, &nt);
    const auto *refs = (const u32 *)osk_ssc_section(t.data(), OSK_SSC_SEC_REFS, nullptr);
    CHECK(nt == 5);
    auto at_form = [&](u32 f) -> const OskSscCell * { for (u32 i = 0; i < n; i++) if (c[i].form_id == f) return &c[i]; return nullptr; };
    auto music = [&](u32 f) -> std::string { const OskSscCell *k = at_form(f); return !k ? "no cell" : k->music_type < nt ? m[k->music_type].name : ""; };
    CHECK(music(0x901) == "MUSCell");
    CHECK(music(0x902) == "MUSLoc");   // the parent location's
    CHECK(music(0x903).empty());       // the region's: asked by the engine
    CHECK(at_form(0x903)->region_count == 2 && refs[at_form(0x903)->first_region + 1] == 0);
    CHECK(music(0x904) == "MUSWorld"); // a region without music does not hide the world's
    CHECK(music(0x905) == "MUSWorld");
    CHECK(music(0x906) == "MUSWorld"); // the real cell 0,0, not the world's persistent one
    CHECK(!at_form(0x900));
    CHECK(music(0x911).empty() && at_form(0x911)->grid_x == 100 && at_form(0x911)->grid_y == -50); // "_NONE" is silence
    CHECK(!at_form(0x912));            // nothing to say
    // the world with the most such cells stands in the header, not in its cells
    const auto *h = (const OskSscHeader *)t.data();
    CHECK(!at_form(0x921) && h->world_music_type[0] == W_C && !std::strcmp(m[h->world_music_type[1]].name, "MUSWorld"));
    for (u32 i = 1; i < n; i++)        // the order the engine searches by
        CHECK(c[i - 1].world < c[i].world || (c[i - 1].world == c[i].world && (c[i - 1].grid_y < c[i].grid_y ||
              (c[i - 1].grid_y == c[i].grid_y && c[i - 1].grid_x < c[i].grid_x))));
    const auto *w = (const OskSscWorld *)osk_ssc_ext2_section(t.data(), (u32)t.size(), OSK_SSC_EXT2_WORLDS, sizeof(OskSscWorld), &nw);
    CHECK(nw == 3 && w[0].form_id == W_A && !std::strcmp(m[w[0].music_type].name, "MUSWorld"));
}

int main() {
    test_places();
    u8 a[32], b[32];
    // Day: GetCurrentTime >= 8 AND <= 18 (MUSExploreDay09 in Skyrim.esm: op 0x60, 0xA0)
    osk::esm::Subrecord d0 = ctda(a, 0x60, 8, 18), d1 = ctda(b, 0xA0, 18, 18);
    bool unknown = true;
    u64 day = ossc::hour_mask_from_ctda({&d0, &d1}, &unknown);
    CHECK(!unknown);
    CHECK(!at(day, 7.5f) && at(day, 8.0f) && at(day, 12) && at(day, 17.9f) && !at(day, 18.5f) && !at(day, 23));
    // Night: >= 22 OR <= 5 (MUSExploreNight06: op 0x61, 0xA1)
    osk::esm::Subrecord n0 = ctda(a, 0x61, 22, 18), n1 = ctda(b, 0xA1, 5, 18);
    u64 night = ossc::hour_mask_from_ctda({&n0, &n1}, &unknown);
    CHECK(at(night, 23) && at(night, 0) && at(night, 4.5f) && !at(night, 5.5f) && !at(night, 12) && at(night, 22.1f));
    // No conditions: all hours. Other functions: true + flagged.
    CHECK(ossc::hour_mask_from_ctda({}, &unknown) == OSK_SSC_ALL_HOURS && !unknown);
    osk::esm::Subrecord k = ctda(a, 0x00, 1, 707);
    CHECK(ossc::hour_mask_from_ctda({&k}, &unknown) == OSK_SSC_ALL_HOURS && unknown);
    // Material table covers the CRCs found in collision.osk.
    CHECK(std::strcmp(ossc::havok_material_name(3741512247u), "MaterialStone") == 0);
    CHECK(std::strcmp(ossc::havok_material_name(3106094762u), "MaterialDirt") == 0);
    CHECK(ossc::havok_material_name(12345u) == nullptr);
    std::printf("soundscape_convert: ok\n");
    return 0;
}
