// Host tests for the B2 world converter. Synthetic records only: every ESM/BSA/STRINGS byte is built here.
#include "esm_reader.h"
#include "strings_table.h"
#include "terrain_convert.h"
#include "world_bsa_list.h"
#include "world_convert.h"
#include "world_math.h"
#include "cell_build.h"

#include "common/pak_writer.h"

#include <osk/hash.h>
#include <osk/mesh.h>
#include <osk/pak.h>
#include <osk/world.h>

#include <zlib.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace osk;
using esm::tag;
using Bytes = std::vector<u8>;

static int g_fail = 0, g_checks = 0;
#define CHECK(c)                                                                 \
    do {                                                                         \
        g_checks++;                                                              \
        if (!(c)) { g_fail++; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } \
    } while (0)
#define CHECK_NEAR(a, b, eps) CHECK(std::fabs((double)(a) - (double)(b)) <= (eps))

// ---------------- builders ----------------
template <typename T> static void put(Bytes &b, const T &v) {
    const u8 *p = (const u8 *)&v;
    b.insert(b.end(), p, p + sizeof(T));
}
static void put_tag(Bytes &b, const char *t) { b.insert(b.end(), t, t + 4); }
static Bytes cat(std::initializer_list<Bytes> parts) {
    Bytes o;
    for (const auto &p : parts) o.insert(o.end(), p.begin(), p.end());
    return o;
}
static Bytes sub(const char *t, const Bytes &data) {
    Bytes b;
    put_tag(b, t);
    put(b, (u16)data.size());
    b.insert(b.end(), data.begin(), data.end());
    return b;
}
static Bytes zs(const std::string &s) { Bytes b(s.begin(), s.end()); b.push_back(0); return b; }
template <typename T> static Bytes pod(const T &v) { Bytes b; put(b, v); return b; }
static Bytes floats(std::initializer_list<f32> f) { Bytes b; for (f32 v : f) put(b, v); return b; }

static Bytes record(const char *t, u32 flags, u32 fid, const Bytes &body, bool compress = false) {
    Bytes data = body;
    if (compress) {
        flags |= esm::REC_COMPRESSED;
        uLongf cl = compressBound(body.size());
        Bytes z(cl);
        compress2(z.data(), &cl, body.data(), body.size(), 9);
        z.resize(cl);
        data.clear();
        put(data, (u32)body.size());
        data.insert(data.end(), z.begin(), z.end());
    }
    Bytes b;
    put_tag(b, t);
    put(b, (u32)data.size());
    put(b, flags);
    put(b, fid);
    put(b, (u32)0);
    put(b, (u16)40);
    put(b, (u16)0);
    b.insert(b.end(), data.begin(), data.end());
    return b;
}
static Bytes group(u32 label, s32 type, const Bytes &contents) {
    Bytes b;
    put_tag(b, "GRUP");
    put(b, (u32)(24 + contents.size()));
    put(b, label);
    put(b, type);
    put(b, (u32)0);
    put(b, (u32)0);
    b.insert(b.end(), contents.begin(), contents.end());
    return b;
}
static u32 label_tag(const char *t) { return tag(*(const char(*)[5])t); }
static u32 grid_label(s16 x, s16 y) { return (u32)(u16)y | ((u32)(u16)x << 16); }
static Bytes tes4(u32 flags, std::initializer_list<std::string> masters) {
    Bytes body = sub("HEDR", floats({1.7f}));
    body.resize(body.size() + 8, 0);  // num records + next id
    body[4] = 12;                      // fix HEDR size: f32 + u32 + u32
    for (const auto &m : masters) body = cat({body, sub("MAST", zs(m)), sub("DATA", Bytes(8, 0))});
    return record("TES4", flags, 0, body);
}
static Bytes refr(u32 fid, u32 flags, u32 base, std::initializer_list<f32> pos_rot, f32 scale = 1.f, bool marker = false) {
    Bytes body = cat({sub("NAME", pod(base)), sub("DATA", floats(pos_rot))});
    if (scale != 1.f) body = cat({body, sub("XSCL", pod(scale))});
    if (marker) body = cat({body, sub("XMRK", {}), sub("FULL", zs("Testville"))});
    return record("REFR", flags, fid, body);
}

// LAND: heights offset 2, deltas row-start 1 elsewhere 0 except col deltas 1 in row 0.
static Bytes make_land(u32 fid) {
    Bytes vhgt;
    put(vhgt, 2.0f);
    for (int y = 0; y < 33; y++)
        for (int x = 0; x < 33; x++) vhgt.push_back((u8)(s8)(x == 0 ? 1 : (y == 0 ? 1 : 0)));
    vhgt.resize(vhgt.size() + 3, 0);
    Bytes vnml, vclr;
    for (int i = 0; i < 33 * 33; i++) { vnml.insert(vnml.end(), {0, 0, 127}); vclr.insert(vclr.end(), {10, 20, 30}); }
    Bytes body = cat({sub("DATA", pod((u32)0x1F)), sub("VNML", vnml), sub("VHGT", vhgt), sub("VCLR", vclr)});
    // quadrant 0: base + one layer fully opaque at vertex 0, half at vertex 1
    auto btxt = [](u32 ltex, u8 q) { Bytes b; put(b, ltex); b.push_back(q); b.push_back(0); put(b, (s16)-1); return sub("BTXT", b); };
    auto atxt = [](u32 ltex, u8 q, u16 layer) { Bytes b; put(b, ltex); b.push_back(q); b.push_back(0); put(b, layer); return sub("ATXT", b); };
    auto vtxt = [](std::initializer_list<std::pair<u16, f32>> e) {
        Bytes b;
        for (auto &p : e) { put(b, p.first); put(b, (u16)0); put(b, p.second); }
        return sub("VTXT", b);
    };
    body = cat({body, btxt(0x200, 0), atxt(0x200, 0, 0), vtxt({{0, 1.0f}, {1, 0.5f}})});
    // quadrant 1: base + 5 layers -> the weakest (layer 2, tiny opacity) is dropped
    body = cat({body, btxt(0x200, 1)});
    for (u16 l = 0; l < 5; l++) body = cat({body, atxt(0x200, 1, l), vtxt({{(u16)(10 + l), l == 2 ? 0.05f : 0.6f}})});
    return record("LAND", 0, fid, body, /*compress=*/true);
}

static Bytes make_base_plugin() {
    Bytes stat = group(label_tag("STAT"), 0,
                       cat({record("STAT", 0, 0x100, cat({sub("EDID", zs("House")), sub("MODL", zs("Architecture\\Test\\House.nif"))})),
                            record("STAT", esm::REC_STAT_MARKER, 0x101, cat({sub("EDID", zs("XMarker")), sub("MODL", zs("marker_x.nif"))}))}));
    Bytes tree = group(label_tag("TREE"), 0, record("TREE", 0, 0x102, sub("MODL", zs("Trees\\Pine.nif"))));
    Bytes furn = group(label_tag("FURN"), 0, record("FURN", 0, 0x103, sub("MODL", zs("Furniture\\WallLeanMarker.nif"))));
    Bytes clut = group(label_tag("STAT"), 0, record("STAT", 0, 0x104, sub("MODL", zs("Clutter\\CivilWar\\CWMapMarkers02.nif"))));
    Bytes txst = group(label_tag("TXST"), 0,
                       record("TXST", 0, 0x201, cat({sub("TX00", zs("Landscape\\Grass01.dds")), sub("TX01", zs("Landscape\\Grass01_n.dds"))})));
    Bytes ltex = group(label_tag("LTEX"), 0, record("LTEX", 0, 0x200, sub("TNAM", pod((u32)0x201))));
    Bytes ldata;
    put(ldata, (s32)-1); put(ldata, (u32)512); ldata.insert(ldata.end(), {255, 200, 100, 0}); put(ldata, (u32)0x9);
    ldata.resize(48, 0);
    Bytes ligh = group(label_tag("LIGH"), 0, record("LIGH", 0, 0x300, cat({sub("DATA", ldata), sub("FNAM", pod(0.75f))})));

    Bytes pcell = record("CELL", esm::REC_PERSISTENT, 0xD74, cat({sub("DATA", pod((u16)0)), sub("XCLC", cat({pod((s32)0), pod((s32)0), pod((u32)0)}))}));
    Bytes pchildren = group(0xD74, esm::GRP_CELL_CHILDREN,
                            group(0xD74, esm::GRP_CELL_PERSISTENT,
                                  cat({refr(0x500, esm::REC_PERSISTENT, 0x100, {4096 + 100, -4096 + 50, 10, 0, 0, 0}),
                                       refr(0x501, esm::REC_PERSISTENT, 0x101, {4096 + 200, -4096 + 60, 12, 0, 0, 0}, 1.f, true),
                                       refr(0x502, esm::REC_PERSISTENT, 0x100, {9 * 4096.f, 9 * 4096.f, 0, 0, 0, 0})}))); // outside
    Bytes cell = record("CELL", 0, 0x600,
                        cat({sub("EDID", zs("TestCell")), sub("DATA", pod((u16)0x2)), sub("XCLC", cat({pod((s32)1), pod((s32)-1), pod((u32)0)})),
                             sub("XCLW", pod(5.0f))}));
    Bytes temp = group(0x600, esm::GRP_CELL_TEMPORARY,
                       cat({refr(0x601, 0, 0x100, {4096 + 1000, -4096 + 1000, 20, 0.1f, 0.2f, 0.3f}, 2.f),
                            refr(0x602, 0, 0x101, {4096 + 10, -4096 + 10, 0, 0, 0, 0}),
                            refr(0x603, esm::REC_INITIALLY_DISABLED | esm::REC_VISIBLE_DISTANT, 0x102, {4096 + 30, -4096 + 30, 0, 0, 0, 0}),
                            refr(0x604, 0, 0x300, {4096 + 40, -4096 + 40, 100, 0, 0, 0}),
                            refr(0x606, 0, 0x103, {4096 + 50, -4096 + 50, 0, 0, 0, 0}),    // furniture marker
                            refr(0x607, 0, 0x104, {4096 + 60, -4096 + 60, 0, 0, 0, 0}),    // visible clutter
                            make_land(0x605)}));
    Bytes cchildren = group(0x600, esm::GRP_CELL_CHILDREN, temp);
    Bytes cell00 = record("CELL", 0, 0x700, cat({sub("EDID", zs("Origin")), sub("XCLC", cat({pod((s32)0), pod((s32)0), pod((u32)0)}))}));
    Bytes block = group(grid_label(0, -1), esm::GRP_EXTERIOR_BLOCK,
                        group(grid_label(0, -1), esm::GRP_EXTERIOR_SUBBLOCK, cat({cell, cchildren, cell00})));
    Bytes wrld = record("WRLD", 0, 0x3C, cat({sub("EDID", zs("Tamriel")), sub("DNAM", floats({-2048.f, -100.f}))}));
    Bytes wgroup = group(label_tag("WRLD"), 0, cat({wrld, group(0x3C, esm::GRP_WORLD_CHILDREN, cat({pcell, pchildren, block}))}));
    return cat({tes4(esm::REC_MASTER, {}), stat, tree, furn, clut, txst, ltex, ligh, wgroup});
}

static Bytes make_patch_plugin() {
    // Masters: Base.esm (index 0). Own records use index 1.
    Bytes stat = group(label_tag("STAT"), 0, record("STAT", 0, 0x00000100, sub("MODL", zs("Architecture\\Test\\House2.nif"))));
    Bytes cell = record("CELL", 0, 0x600,
                        cat({sub("EDID", zs("TestCell")), sub("DATA", pod((u16)0x2)), sub("XCLC", cat({pod((s32)1), pod((s32)-1), pod((u32)0)})),
                             sub("XCLW", pod(5.0f))}));
    Bytes temp = group(0x600, esm::GRP_CELL_TEMPORARY,
                       cat({refr(0x601, 0, 0x100, {4096 + 1500, -4096 + 1500, 20, 0.1f, 0.2f, 0.3f}, 2.f),   // moved
                            refr(0x01000001, 0, 0x102, {4096 + 2000, -4096 + 2000, 0, 0, 0, 0}),                // new record
                            record("REFR", esm::REC_DELETED, 0x603, {})}));                                       // deleted
    Bytes block = group(grid_label(0, -1), esm::GRP_EXTERIOR_BLOCK,
                        group(grid_label(0, -1), esm::GRP_EXTERIOR_SUBBLOCK, cat({cell, group(0x600, esm::GRP_CELL_CHILDREN, temp)})));
    Bytes wrld = record("WRLD", 0, 0x3C, cat({sub("EDID", zs("Tamriel")), sub("DNAM", floats({-2048.f, -100.f}))}));
    Bytes wgroup = group(label_tag("WRLD"), 0, cat({wrld, group(0x3C, esm::GRP_WORLD_CHILDREN, block)}));
    return cat({tes4(esm::REC_MASTER, {"Base.esm"}), stat, wgroup});
}

// ---------------- tests ----------------
static void test_euler() {
    // closed form == Rx(-x) * Ry(-y) * Rz(-z)
    const f32 rot[3] = {0.3f, -0.7f, 1.9f}, pos[3] = {1, 2, 3};
    f32 m[12];
    world::skyrim_ref_matrix(pos, rot, 2.f, m);
    auto R = [](int axis, double a, double o[9]) {
        double c = std::cos(a), s = std::sin(a);
        double x[9] = {1, 0, 0, 0, c, -s, 0, s, c}, y[9] = {c, 0, s, 0, 1, 0, -s, 0, c}, z[9] = {c, -s, 0, s, c, 0, 0, 0, 1};
        std::memcpy(o, axis == 0 ? x : axis == 1 ? y : z, sizeof x);
    };
    auto mul = [](const double a[9], const double b[9], double o[9]) {
        for (int i = 0; i < 3; i++)
            for (int j = 0; j < 3; j++) o[i * 3 + j] = a[i * 3] * b[j] + a[i * 3 + 1] * b[3 + j] + a[i * 3 + 2] * b[6 + j];
    };
    double rx[9], ry[9], rz[9], t[9], e[9];
    R(0, -rot[0], rx); R(1, -rot[1], ry); R(2, -rot[2], rz);
    mul(rx, ry, t);
    mul(t, rz, e);
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) CHECK_NEAR(m[i * 4 + j], 2.0 * e[i * 3 + j], 1e-5);
        CHECK_NEAR(m[i * 4 + 3], pos[i], 0);
    }
    // Heading: rz = +90 deg turns the object's forward (+Y, north) to face east (+X): clockwise seen from above.
    const f32 r90[3] = {0, 0, (f32)(M_PI / 2)}, z0[3] = {0, 0, 0}, fwd[3] = {0, 1, 0};
    world::skyrim_ref_matrix(z0, r90, 1.f, m);
    f32 o[3];
    world::xform_point(m, fwd, o);
    CHECK_NEAR(o[0], 1, 1e-6); CHECK_NEAR(o[1], 0, 1e-6); CHECK_NEAR(o[2], 0, 1e-6);
    // rx = +90 deg tips forward (+Y) down to -Z?  Rx(-90) maps +Y to -Z.
    const f32 rx90[3] = {(f32)(M_PI / 2), 0, 0};
    world::skyrim_ref_matrix(z0, rx90, 1.f, m);
    world::xform_point(m, fwd, o);
    CHECK_NEAR(o[2], -1, 1e-6);
    // Order matters: with rx and rz both set the XYZ convention differs from the ZYX alternative.
    const f32 mix[3] = {0.4f, 0.0f, 1.0f};
    f32 alt[9];
    world::skyrim_ref_matrix(z0, mix, 1.f, m);
    world::skyrim_ref_matrix_zyx_alt(mix, alt);
    CHECK(std::fabs(m[2] - alt[2]) > 0.1f || std::fabs(m[6] - alt[5]) > 0.1f);
    CHECK(world::grid_of(-0.5f) == -1 && world::grid_of(4095.9f) == 0 && world::grid_of(4096.f) == 1);
}

static void test_vhgt() {
    Bytes v;
    put(v, 1.0f);
    for (int i = 0; i < 33 * 33; i++) v.push_back(1);
    v.resize(v.size() + 3, 0);
    f32 h[33 * 33];
    world::decode_vhgt(v.data(), (u32)v.size(), h);
    // row y start = 1 + (y+1); x adds x  => h = 8 * (2 + y + x)
    CHECK_NEAR(h[0], 16, 0);
    CHECK_NEAR(h[32], 8 * (2 + 32), 0);
    CHECK_NEAR(h[32 * 33], 8 * (2 + 32), 0);
    CHECK_NEAR(h[32 * 33 + 32], 8 * (2 + 64), 0);
    CHECK_NEAR(h[5 * 33 + 7], 8 * (2 + 5 + 7), 0);
}

static void test_strings() {
    // STRINGS: 2 entries
    Bytes data = zs("Riverwood");
    u32 off2 = (u32)data.size();
    Bytes w = zs("Whiterun");
    data.insert(data.end(), w.begin(), w.end());
    Bytes t;
    put(t, (u32)2); put(t, (u32)data.size());
    put(t, (u32)7); put(t, (u32)0);
    put(t, (u32)9); put(t, off2);
    t.insert(t.end(), data.begin(), data.end());
    esm::StringTables st;
    CHECK(st.add_table("Test.esm", t.data(), t.size(), 0));
    CHECK(st.lookup("test.ESM", 7) == "Riverwood");
    CHECK(st.lookup("Test.esm", 9) == "Whiterun");
    CHECK(st.lookup("Test.esm", 8).empty());
    // DLSTRINGS: length-prefixed
    Bytes d2;
    put(d2, (u32)6);
    Bytes s2 = zs("Hello");
    d2.insert(d2.end(), s2.begin(), s2.end());
    Bytes t2;
    put(t2, (u32)1); put(t2, (u32)d2.size()); put(t2, (u32)42); put(t2, (u32)0);
    t2.insert(t2.end(), d2.begin(), d2.end());
    CHECK(st.add_table("Test.esm", t2.data(), t2.size(), 1));
    CHECK(st.lookup("Test.esm", 42) == "Hello");
}

static void test_bsa_list() {
    // v104, flags 3 (dir names + file names), 2 folders.
    struct F { std::string dir; std::vector<std::string> files; };
    std::vector<F> fs = {{"meshes\\terrain\\tamriel", {"tamriel.4.0.-4.btr", "tamriel.8.0.-8.btr"}},
                         {"meshes\\terrain\\tamriel\\objects", {"tamriel.4.0.-4.bto"}}};
    u32 nfile = 0, dnl = 0, fnl = 0;
    for (auto &f : fs) { nfile += (u32)f.files.size(); dnl += (u32)f.dir.size() + 1; for (auto &n : f.files) fnl += (u32)n.size() + 1; }
    Bytes b;
    b.insert(b.end(), {'B', 'S', 'A', 0});
    put(b, (u32)104); put(b, (u32)36); put(b, (u32)3); put(b, (u32)fs.size()); put(b, nfile); put(b, dnl); put(b, fnl); put(b, (u32)0);
    for (auto &f : fs) { put(b, (u64)0); put(b, (u32)f.files.size()); put(b, (u32)0); }
    for (auto &f : fs) {
        b.push_back((u8)(f.dir.size() + 1));
        b.insert(b.end(), f.dir.begin(), f.dir.end());
        b.push_back(0);
        for (size_t i = 0; i < f.files.size(); i++) { put(b, (u64)0); put(b, (u32)0); put(b, (u32)0); }
    }
    for (auto &f : fs) for (auto &n : f.files) { b.insert(b.end(), n.begin(), n.end()); b.push_back(0); }
    std::vector<std::string> out;
    std::string err;
    CHECK(world::bsa_list_files_mem(b.data(), b.size(), out, &err));
    CHECK(out.size() == 3);
    if (out.size() == 3) {
        CHECK(out[0] == "meshes/terrain/tamriel/tamriel.4.0.-4.btr");
        CHECK(out[2] == "meshes/terrain/tamriel/objects/tamriel.4.0.-4.bto");
    }
}

static void test_paths() {
    CHECK(esm::normalize_asset_path("Architecture\\Whiterun\\WRBuild01.nif", "meshes/") == "meshes/architecture/whiterun/wrbuild01.nif");
    CHECK(esm::normalize_asset_path("Meshes\\Foo.NIF", "meshes/") == "meshes/foo.nif");
    CHECK(esm::normalize_asset_path("Data\\Textures\\Landscape\\Dirt01.dds", "textures/") == "textures/landscape/dirt01.dds");
    CHECK(esm::normalize_asset_path("Landscape\\\\Dirt01.dds", "textures/") == "textures/landscape/dirt01.dds");
}

static esm::LoadOrder *make_load_order(bool with_patch) {
    auto *lo = new esm::LoadOrder();
    lo->add_bytes("Base.esm", make_base_plugin());
    if (with_patch) lo->add_bytes("Patch.esm", make_patch_plugin());
    std::string err;
    bool ok = lo->build(&err);
    if (!ok) std::printf("build error: %s\n", err.c_str());
    CHECK(ok);
    return lo;
}

static void test_load_order() {
    std::unique_ptr<esm::LoadOrder> lo(make_load_order(true));
    // override: STAT 0x100 comes from Patch.esm
    const esm::Record *r = lo->winner(0x100);
    CHECK(r && r->plugin == 1);
    esm::RecordData d;
    CHECK(r && lo->read(*r, d));
    CHECK(d.zstring(tag("MODL")) == "Architecture\\Test\\House2.nif");
    CHECK(lo->occurrences(0x100).size() == 2);
    // new record in the patch keeps its own index
    CHECK(lo->winner(0x01000001) != nullptr);
    CHECK(lo->resolve(1, 0x00000123) == 0x00000123);
    CHECK(lo->resolve(1, 0x01000123) == 0x01000123);
    CHECK(lo->resolve(1, 0x05000123) == 0x01000123);  // indices beyond the master list -> own
    // deleted override wins
    const esm::Record *del = lo->winner(0x603);
    CHECK(del && del->deleted());
    // compressed LAND decodes, carries parent cell context
    const esm::Record *land = lo->winner(0x605);
    CHECK(land && land->compressed() && land->parent_cell == 0x600 && land->parent_world == 0x3C);
    CHECK(land && land->group_kind == esm::GRP_CELL_TEMPORARY);
    CHECK(land && lo->read(*land, d) && d.find(tag("VHGT")) != nullptr);
    // persistent ref context
    const esm::Record *p = lo->winner(0x500);
    CHECK(p && p->group_kind == esm::GRP_CELL_PERSISTENT && p->parent_cell == 0xD74);
    CHECK(lo->find_by_editor_id(tag("WRLD"), "tamriel") == lo->winner(0x3C));

    // master remap with a plugin that only lists Patch.esm as master: its index 0 -> load 1, own -> load 2
    esm::LoadOrder lo2;
    lo2.add_bytes("Base.esm", make_base_plugin());
    lo2.add_bytes("Patch.esm", make_patch_plugin());
    Bytes p3 = cat({tes4(0, {"Patch.esm"}),
                    group(label_tag("STAT"), 0, cat({record("STAT", 0, 0x00000777, sub("MODL", zs("a.nif"))),
                                                     record("STAT", 0, 0x01000888, sub("MODL", zs("b.nif")))}))});
    lo2.add_bytes("Third.esp", p3);
    std::string err;
    CHECK(lo2.build(&err));
    CHECK(lo2.winner(0x01000777) != nullptr);
    CHECK(lo2.winner(0x02000888) != nullptr);
    // missing master is an error
    esm::LoadOrder lo3;
    lo3.add_bytes("Patch.esm", make_patch_plugin());
    CHECK(!lo3.build(&err));
}

static const OskCellRef *find_ref(const Bytes &cell, u32 fid) {
    const OskCellHeader *h = (const OskCellHeader *)cell.data();
    const OskCellRef *r = (const OskCellRef *)(cell.data() + h->ref_offset);
    for (u32 i = 0; i < h->ref_count; i++) if (r[i].form_id == fid) return &r[i];
    return nullptr;
}

static void test_convert(const std::string &tmpdir) {
    std::unique_ptr<esm::LoadOrder> lo(make_load_order(true));
    world::Options opt;
    opt.min_x = 0; opt.max_x = 1; opt.min_y = -1; opt.max_y = 0;
    opt.archive_files = {"meshes/terrain/tamriel/tamriel.4.0.-4.btr", "meshes/terrain/tamriel/objects/tamriel.4.0.-4.bto",
                         "meshes/terrain/tamriel/tamriel.4.100.100.btr", "meshes/terrain/tamriel/tamriel.32.-64.-64.btr",
                         "meshes/terrain/tamriel/tamriel.4.0.-4.dds", "meshes/terrain/other/other.4.0.0.btr",
                         // T-WORLD: terrain LOD blocks need their diffuse in the archives; tamriel.8.0.-8 has none
                         "textures/terrain/tamriel/tamriel.4.0.-4.dds", "textures/terrain/tamriel/tamriel.32.-64.-64.dds",
                         "textures/terrain/tamriel/tamriel.4.100.100.dds", "meshes/terrain/tamriel/tamriel.8.0.-8.btr"};
    opt.lod_margin[0] = 8;
    world::Result res;
    std::string err;
    bool ok = world::convert_world(*lo, opt, res, &err);
    if (!ok) std::printf("convert error: %s\n", err.c_str());
    CHECK(ok);
    CHECK(res.world_form_id == 0x3C);
    const Bytes *cell = nullptr, *cell00 = nullptr, *terrain = nullptr, *windex = nullptr;
    for (const auto &p : res.payloads) {
        if (p.key == osk_synth_key(OSK_ASSET_CELL, 0x3C, 1, (u32)-1)) cell = &p.bytes;
        if (p.key == osk_synth_key(OSK_ASSET_CELL, 0x3C, 0, 0)) cell00 = &p.bytes;
        if (p.key == osk_synth_key(OSK_ASSET_TERRAIN, 0x3C, 1, (u32)-1)) terrain = &p.bytes;
        if (p.key == osk_synth_key(OSK_ASSET_WORLD, 0x3C, 0, 0)) windex = &p.bytes;
    }
    CHECK(cell && cell00 && terrain && windex);
    if (!cell || !cell00 || !terrain || !windex) return;

    // persistent world cell must not replace the real (0,0) cell
    CHECK(((const OskCellHeader *)cell00->data())->form_id == 0x700);

    const OskCellHeader *ch = (const OskCellHeader *)cell->data();
    CHECK(ch->magic == OSK_CELL_MAGIC && ch->version == OSK_WORLD_VERSION);
    CHECK(ch->form_id == 0x600 && ch->world_form_id == 0x3C && ch->grid_x == 1 && ch->grid_y == -1);
    // HAS_EXT (B3 side table): the cell holds a light ref, so an OSKX table with full light data exists.
    CHECK(ch->flags == (OSK_CELLF_EXTERIOR | OSK_CELLF_HAS_TERRAIN | OSK_CELLF_HAS_WATER | OSK_CELLF_HAS_EXT));
    {
        const u64 ck = osk_synth_key(OSK_ASSET_CELL, 0x3C, 1, (u32)-1);
        const Bytes *xb = nullptr;
        for (const auto &p : res.payloads)
            if (p.key == osk_synth_key(OSK_ASSET_RECORDS, OSK_CELLX_KIND, (u32)ck, (u32)(ck >> 32))) xb = &p.bytes;
        CHECK(xb != nullptr);
        if (xb) {
            const OskCellExtHeader *xh = (const OskCellExtHeader *)xb->data();
            CHECK(xh->magic == OSK_CELLX_MAGIC && xh->cell_key == ck && xh->light_count == 1 && xh->door_count == 0);
            CHECK(xh->flags == ch->flags);
            const OskCellLightExt *le = (const OskCellLightExt *)(xb->data() + xh->light_offset);
            CHECK(le->form_id == 0x604 && le->base_form_id == 0x300 && le->flags == 0x9 && le->base_radius == 512.f);
        }
    }
    CHECK_NEAR(ch->water_height, 5.0, 0);
    CHECK(std::string(ch->editor_id) == "TestCell");
    CHECK(ch->terrain_key == osk_synth_key(OSK_ASSET_TERRAIN, 0x3C, 1, (u32)-1));
    // refs: 0x500 (persistent, reassigned), 0x501 (map marker), 0x601 (moved by patch), 0x602 (marker), 0x604 (light),
    // 0x01000001 (new); 0x603 deleted; 0x502 outside region.
    CHECK(ch->ref_count == 8);
    CHECK(ch->ref_offset % 16 == 0 && ch->mesh_offset % 8 == 0);
    CHECK(find_ref(*cell, 0x603) == nullptr && find_ref(*cell, 0x502) == nullptr);
    const OskCellRef *r500 = find_ref(*cell, 0x500), *r501 = find_ref(*cell, 0x501), *r601 = find_ref(*cell, 0x601),
                     *r602 = find_ref(*cell, 0x602), *r604 = find_ref(*cell, 0x604), *rnew = find_ref(*cell, 0x01000001);
    CHECK(r500 && r501 && r601 && r602 && r604 && rnew);
    if (!(r500 && r501 && r601 && r602 && r604 && rnew)) return;
    CHECK(r500->flags & OSK_REFF_PERSISTENT);
    CHECK(r501->flags & OSK_REFF_MARKER && r501->mesh_index == 0xFFFF);
    CHECK(r602->flags & OSK_REFF_MARKER && r602->mesh_index == 0xFFFF);
    CHECK(r604->flags & OSK_REFF_LIGHT && r604->mesh_index == 0xFFFF);
    CHECK(rnew->base_form_id == 0x102 && (rnew->flags & OSK_REFF_FLORA));
    CHECK_NEAR(r601->pos[0], 4096 + 1500, 0);  // patch override position
    CHECK_NEAR(r601->scale, 2.0, 0);
    CHECK(r601->base_form_id == 0x100 && r601->mesh_index != 0xFFFF);
    f32 m[12];
    world::skyrim_ref_matrix(r601->pos, r601->rot, r601->scale, m);
    for (int i = 0; i < 12; i++) CHECK_NEAR(r601->world[i], m[i], 1e-6);
    CHECK(r601->flags & OSK_REFF_SPHERE_ESTIMATED);
    CHECK_NEAR(r601->sphere[3], opt.placeholder_radius * 2, 1e-3);
    const u64 *mk = (const u64 *)(cell->data() + ch->mesh_offset);
    CHECK(mk[r601->mesh_index] == osk_path_key("meshes/architecture/test/house2.nif"));
    // house2 + pine + cwmapmarkers02 + wallleanmarker: a model named *marker.nif outside markers/ is judged by its shapes
    // (Furniture\BlacksmithForgeMarker.nif is the whole Riverwood forge); with no meshes_nonrender.txt it is drawn
    CHECK(ch->mesh_count == 4);
    const OskCellRef *r606 = find_ref(*cell, 0x606), *r607 = find_ref(*cell, 0x607);
    CHECK(r606 && !(r606->flags & OSK_REFF_MARKER) && r606->mesh_index != 0xFFFF);
    CHECK(r607 && !(r607->flags & OSK_REFF_MARKER) && r607->mesh_index != 0xFFFF);
    // light
    CHECK(ch->light_count == 1);
    const OskCellLight *L = (const OskCellLight *)(cell->data() + ch->light_offset);
    CHECK(L->form_id == 0x604 && L->radius == 512 && L->color[0] == 255 && L->color[3] == 0x9);
    CHECK_NEAR(L->fade, 0.75, 1e-6);
    CHECK(res.meshes.count("meshes/architecture/test/house2.nif") && res.meshes.count("meshes/trees/pine.nif"));
    CHECK(!res.meshes.count("meshes/marker_x.nif"));

    // terrain
    const OskTerrainHeader *th = (const OskTerrainHeader *)terrain->data();
    CHECK(th->magic == OSK_TERRAIN_MAGIC && th->vertex_format == OSK_VF_TERRAIN && th->grid_x == 1 && th->grid_y == -1);
    CHECK(th->index_count == 1536);
    // heights: offset 2, col0 deltas 1 => row start = 2 + (y+1); row 0 cols add 1 => h(0,x) = 8*(3+x); h(y,x>0, y>0) = 8*(3+y)
    CHECK_NEAR(th->z_min, 8 * 3, 0);
    CHECK_NEAR(th->z_max, 8 * (3 + 32), 0);
    for (int q = 0; q < 4; q++) {
        CHECK(th->quad[q].vertex_offset % 16 == 0 && th->quad[q].weight_offset % 16 == 0);
        CHECK(th->quad[q].layer_keys[0] == osk_path_key("textures/landscape/grass01.dds") || q >= 2);
    }
    CHECK(th->quad[0].layer_count == 2 && th->quad[0].dropped_layers == 0);
    /* In raw-sum mode (default), duplicate LTEX 0x200 overlays on quad 1 merge into one overlay. */
    CHECK(th->quad[1].layer_count == 2 && th->quad[1].dropped_layers == 0);
    CHECK(th->quad[2].layer_count == 1 && th->quad[2].layer_keys[0] == osk_path_key("textures/landscape/dirt02.dds"));
    // dequantised vertex position of quad 3 (NE) corner (16,16) = global (32,32)
    auto vpos = [&](int q, int v, f32 out[3]) {
        const s16 *p = (const s16 *)(terrain->data() + th->quad[q].vertex_offset + v * 16);
        for (int k = 0; k < 3; k++) out[k] = p[k] * th->pos_scale[k] + th->pos_bias[k];
    };
    f32 p[3];
    vpos(3, 16 * 17 + 16, p);
    CHECK_NEAR(p[0], 2 * 4096, 1e-3); CHECK_NEAR(p[1], 0, 1e-3); CHECK_NEAR(p[2], 8 * (3 + 32), 1e-3);
    vpos(0, 3, p);  // (x=3, y=0)
    CHECK_NEAR(p[0], 4096 + 3 * 128, 1e-3); CHECK_NEAR(p[1], -4096, 1e-3); CHECK_NEAR(p[2], 8 * (3 + 3), 1e-3);
    // shared edge duplicated: quad0 (16, y) == quad1 (0, y)
    f32 a[3], b[3];
    vpos(0, 5 * 17 + 16, a);
    vpos(1, 5 * 17 + 0, b);
    CHECK(a[0] == b[0] && a[1] == b[1] && a[2] == b[2]);
    const u8 *vb = terrain->data() + th->quad[0].vertex_offset;
    CHECK((s8)vb[10] == 127 && vb[12] == 10 && vb[13] == 20 && vb[14] == 30 && vb[15] == 255);
    // weights: quad 0 layer 1 opacity 1 at v0 -> 255; 0.5 at v1 -> ~128
    const u8 *w = terrain->data() + th->quad[0].weight_offset;
    CHECK(w[0] == 255 && (w[4] == 127 || w[4] == 128) && w[8] == 0);
    // quad 1: 4 kept layers; vertex 10 (layer 0, opacity .6) -> weight 0.6
    const u8 *w1 = terrain->data() + th->quad[1].weight_offset;
    CHECK(std::abs((int)w1[10 * 4 + 0] - 153) <= 1);
    for (int v = 0; v < 289; v++) CHECK(w1[v * 4] + w1[v * 4 + 1] + w1[v * 4 + 2] + w1[v * 4 + 3] <= 255);
    const u16 *idx = (const u16 *)(terrain->data() + th->index_offset);
    CHECK(idx[0] == 0 && idx[1] == 1 && idx[2] == 18 && idx[1535] == 16 * 17 + 15);

    // world index
    const OskWorldHeader *wh = (const OskWorldHeader *)windex->data();
    CHECK(wh->magic == OSK_WORLD_MAGIC && wh->world_form_id == 0x3C && std::string(wh->editor_id) == "Tamriel");
    CHECK(wh->cell_count == 2 && wh->min_x == 0 && wh->max_y == 0);
    CHECK_NEAR(wh->default_water_height, -100, 0);
    const OskWorldCellEntry *ce = (const OskWorldCellEntry *)(windex->data() + wh->cell_offset);
    CHECK(ce[0].grid_y == -1 && ce[0].grid_x == 1 && ce[1].grid_y == 0);
    CHECK(ce[0].ref_count == 5);  // 0x500, 0x601, 0x606, 0x607, 0x01000001 render
    CHECK(wh->lod_count == 3);    // L4 btr + bto near region, L32 always; L4 at (100,100) out of margin
    const OskWorldLodEntry *le = (const OskWorldLodEntry *)(windex->data() + wh->lod_offset);
    CHECK(le[0].kind == 0 && le[0].level == 4 && le[0].grid_x == 0 && le[0].grid_y == -4 &&
          le[0].mesh_key == osk_path_key("meshes/terrain/tamriel/tamriel.4.0.-4.btr"));
    CHECK(le[2].kind == 1 && le[2].level == 4);
    CHECK(res.meshes.count("meshes/terrain/tamriel/objects/tamriel.4.0.-4.bto"));
    CHECK(!res.meshes.count("meshes/terrain/tamriel/tamriel.8.0.-8.btr")); // T-WORLD: no diffuse -> not indexed
    CHECK(res.report.find("terrain LOD blocks dropped: diffuse texture not in the archives: 1") != std::string::npos);
    // landscape diffuse only: the TXST normal map (TX01) is not sampled by the terrain shader and is not packed
    CHECK(res.textures.count("textures/landscape/grass01.dds") && !res.textures.count("textures/landscape/grass01_n.dds"));
    CHECK(res.refs_csv.find("0x01000001,0x00000102,TREE") != std::string::npos);

    // --mesh-pak refinement: a meshes.osk with a sphere for house2.nif
    std::string mp = tmpdir + "/oskc_world_test_meshes.osk";
    {
        PakWriter pw;
        CHECK(pw.open(mp));
        OskMeshHeader mh{};
        mh.magic = OSK_MESH_MAGIC;
        mh.version = OSK_MESH_VERSION;
        mh.sphere[0] = 10; mh.sphere[1] = 0; mh.sphere[2] = 5; mh.sphere[3] = 100;
        pw.add(osk_path_key("meshes/architecture/test/house2.nif"), OSK_ASSET_MESH, &mh, sizeof mh, "meshes/architecture/test/house2.nif");
        CHECK(pw.finish());
    }
    // osk-mesh's list of models whose every shape is editor-only, next to the pak: their refs are markers
    std::string nr = tmpdir + "/meshes_nonrender.txt";
    if (FILE *f = std::fopen(nr.c_str(), "wb")) { std::fputs("meshes/furniture/wallleanmarker.nif\n", f); std::fclose(f); }
    opt.mesh_pak = mp;
    world::Result res2;
    CHECK(world::convert_world(*lo, opt, res2, &err));
    for (const auto &pl : res2.payloads) {
        if (pl.key != osk_synth_key(OSK_ASSET_CELL, 0x3C, 1, (u32)-1)) continue;
        const OskCellRef *r = find_ref(pl.bytes, 0x601);
        CHECK(r && !(r->flags & OSK_REFF_SPHERE_ESTIMATED));
        if (r) {
            f32 c[3], lc[3] = {10, 0, 5};
            world::xform_point(r->world, lc, c);
            CHECK_NEAR(r->sphere[0], c[0], 1e-3); CHECK_NEAR(r->sphere[2], c[2], 1e-3); CHECK_NEAR(r->sphere[3], 200, 1e-4);
        }
        const OskCellRef *t = find_ref(pl.bytes, 0x01000001);  // pine not in pak -> still estimated
        CHECK(t && (t->flags & OSK_REFF_SPHERE_ESTIMATED));
        const OskCellRef *lean = find_ref(pl.bytes, 0x606);  // listed in meshes_nonrender.txt
        CHECK(lean && (lean->flags & OSK_REFF_MARKER) && lean->mesh_index == 0xFFFF);
    }
    std::remove(mp.c_str());
    std::remove(nr.c_str());

    // Without the patch, 0x603 exists (disabled + visible distant) and 0x601 sits at the original position
    std::unique_ptr<esm::LoadOrder> lob(make_load_order(false));
    world::Result res3;
    opt.mesh_pak.clear();
    CHECK(world::convert_world(*lob, opt, res3, &err));
    for (const auto &pl : res3.payloads) {
        if (pl.key != osk_synth_key(OSK_ASSET_CELL, 0x3C, 1, (u32)-1)) continue;
        const OskCellRef *r = find_ref(pl.bytes, 0x603);
        CHECK(r && (r->flags & OSK_REFF_DISABLED) && (r->flags & OSK_REFF_VISIBLE_DISTANT));
        const OskCellRef *r1 = find_ref(pl.bytes, 0x601);
        CHECK(r1 && r1->pos[0] == 4096 + 1000);
        const OskCellHeader *h = (const OskCellHeader *)pl.bytes.data();
        const u64 *k = (const u64 *)(pl.bytes.data() + h->mesh_offset);
        CHECK(r1 && k[r1->mesh_index] == osk_path_key("meshes/architecture/test/house.nif"));
    }
}

int main(int argc, char **argv) {
    std::string tmp = argc > 1 ? argv[1] : ".";
    test_paths();
    test_euler();
    test_vhgt();
    test_strings();
    test_bsa_list();
    test_load_order();
    test_convert(tmp);
    std::printf("oskc_world_test: %d checks, %d failures\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
