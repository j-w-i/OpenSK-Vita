// Host tests for the B3 converters: interiors, lighting templates, door links, rooms/portals, OSKX side tables,
// records.osk tables. Synthetic records only (tests/oskc_world_builders.h); never Bethesda data.
#include <osk/landscape.h>
#include "oskc_world_builders.h"

#include "cell_build.h"
#include "cell_interior.h"
#include "dialogue_records.h"
#include "navmesh_convert.h"
#include "quest_records.h"
#include "records_convert.h"
#include "records_guard.h"
#include "common/pak_writer.h"
#include "strings_table.h"
#include "world_convert.h"

#include <osk/hash.h>
#include <osk/navmesh.h>
#include <osk/pak.h>
#include <osk/records_dialogue.h>
#include <osk/records_quest.h>
#include <osk/world.h>

#include <sys/stat.h>

#include <memory>

using namespace osk;
namespace esm = osk::esm;

static Bytes xcll(const u8 amb[3], const u8 dir[3], f32 fog_near, f32 fog_far, s32 rot_xy, s32 rot_z, f32 fog_power,
                  u32 inherit) {
    Bytes b(92, 0);
    b[0] = amb[0]; b[1] = amb[1]; b[2] = amb[2];
    b[4] = dir[0]; b[5] = dir[1]; b[6] = dir[2];
    b[8] = 7; b[9] = 8; b[10] = 9;                       // fog near colour
    std::memcpy(&b[12], &fog_near, 4);
    std::memcpy(&b[16], &fog_far, 4);
    std::memcpy(&b[20], &rot_xy, 4);
    std::memcpy(&b[24], &rot_z, 4);
    f32 one = 1.f, clip = 5000.f, fmax = 0.5f, fb = 100.f, fe = 200.f;
    std::memcpy(&b[28], &one, 4);
    std::memcpy(&b[32], &clip, 4);
    std::memcpy(&b[36], &fog_power, 4);
    for (int i = 0; i < 24; i++) b[40 + i] = (u8)(50 + i);  // directional ambient
    b[72] = 11; b[73] = 12; b[74] = 13;                     // fog far colour
    std::memcpy(&b[76], &fmax, 4);
    std::memcpy(&b[80], &fb, 4);
    std::memcpy(&b[84], &fe, 4);
    std::memcpy(&b[88], &inherit, 4);
    return b;
}
static Bytes xtel(u32 door, std::initializer_list<f32> pos_rot, u32 flags) {
    Bytes b = pod(door);
    for (f32 v : pos_rot) put(b, v);
    put(b, flags);
    return b;
}

// Base.esm: STAT house + room/portal markers, DOOR, LIGH, LGTM, Tamriel with a door in its persistent cell, two interiors.
static Bytes make_plugin() {
    Bytes stat = group(label_tag("STAT"), 0,
                       cat({record("STAT", 0, 0x100, cat({sub("EDID", zs("House")), sub("MODL", zs("Architecture\\Test\\House.nif"))})),
                            record("STAT", esm::REC_STAT_MARKER, 0x1F, cat({sub("EDID", zs("RoomMarker"))})),
                            record("STAT", esm::REC_STAT_MARKER, 0x20, cat({sub("EDID", zs("PortalMarker"))}))}));
    Bytes door = group(label_tag("DOOR"), 0, record("DOOR", 0, 0x310, cat({sub("EDID", zs("TestDoor")), sub("MODL", zs("Doors\\Door01.nif"))})));
    Bytes ldata;
    put(ldata, (s32)-1); put(ldata, (u32)300); ldata.insert(ldata.end(), {200, 150, 100, 0}); put(ldata, (u32)0x1009);
    for (f32 v : {1.5f, 90.f, 5.f, 0.25f, 0.2f, 3.f}) put(ldata, v);
    ldata.resize(48, 0);
    Bytes ligh = group(label_tag("LIGH"), 0, record("LIGH", 0, 0x300, cat({sub("DATA", ldata), sub("FNAM", pod(0.5f))})));
    const u8 tamb[3] = {100, 110, 120}, tdir[3] = {1, 2, 3};
    Bytes dalc(32, 0);
    for (int i = 0; i < 24; i++) dalc[i] = (u8)(200 + i);
    Bytes lgtm = group(label_tag("LGTM"), 0,
                       record("LGTM", 0, 0x900, cat({sub("EDID", zs("TestTemplate")), sub("DATA", xcll(tamb, tdir, 300.f, 3000.f, 0, 90, 0.7f, 0)),
                                                     sub("DALC", dalc)})));
    // Tamriel with a door ref in the persistent world cell, leading to interior door 0x802.
    Bytes pcell = record("CELL", esm::REC_PERSISTENT, 0xD74, cat({sub("DATA", pod((u16)0))}));
    Bytes pdoor = record("REFR", esm::REC_PERSISTENT, 0x701,
                         cat({sub("NAME", pod((u32)0x310)), sub("XTEL", xtel(0x802, {10, 20, 30, 0, 0, 1.5f}, 0)),
                              sub("DATA", floats({2 * 4096.f + 100, 50, 0, 0, 0, 0}))}));
    Bytes pchildren = group(0xD74, esm::GRP_CELL_CHILDREN, group(0xD74, esm::GRP_CELL_PERSISTENT, pdoor));
    Bytes ecell = record("CELL", 0, 0x710, cat({sub("EDID", zs("Ext")), sub("DATA", pod((u16)0)), sub("XCLC", cat({pod((s32)2), pod((s32)0), pod((u32)0)}))}));
    Bytes block = group(grid_label(0, 0), esm::GRP_EXTERIOR_BLOCK, group(grid_label(0, 0), esm::GRP_EXTERIOR_SUBBLOCK, ecell));
    Bytes wrld = record("WRLD", 0, 0x3C, cat({sub("EDID", zs("Tamriel")), sub("DNAM", floats({-2048.f, -100.f}))}));
    Bytes wgroup = group(label_tag("WRLD"), 0, cat({wrld, group(0x3C, esm::GRP_WORLD_CHILDREN, cat({pcell, pchildren, block}))}));

    // Interior 0x800: own XCLL inheriting ambient (0x1) from LGTM 0x900.
    const u8 camb[3] = {1, 1, 1}, cdir[3] = {40, 50, 60};
    Bytes icell = record("CELL", 0, 0x800,
                         cat({sub("EDID", zs("TestInn")), sub("DATA", pod((u16)0x1)), sub("XCLL", xcll(camb, cdir, 64.f, 4000.f, 45, 180, 1.f, 0x1)),
                              sub("LTMP", pod((u32)0x900)), sub("XCAS", pod((u32)0x123))}));
    Bytes lig_ref = record("REFR", 0, 0x801,
                           cat({sub("NAME", pod((u32)0x300)), sub("XRDS", pod(512.f)), sub("XLIG", floats({5.f, 0.25f, 900.f, 1.f})),
                                sub("DATA", floats({100, 200, 300, 0, 0, 0}))}));
    Bytes door_ref = record("REFR", 0, 0x802,
                            cat({sub("NAME", pod((u32)0x310)), sub("XTEL", xtel(0x701, {2 * 4096.f + 120, 60, 5, 0, 0, 3.f}, 1)),
                                 sub("XLOC", Bytes(20, 0)), sub("DATA", floats({0, 0, 0, 0, 0, 0}))}));
    Bytes xprm = floats({704, 128, 720, 0, 0.5f, 1, 0.2f});
    put(xprm, (u32)1);
    Bytes room = record("REFR", 0, 0x803,
                        cat({sub("NAME", pod((u32)0x1F)), sub("XMBO", floats({704, 128, 720})), sub("XPRM", xprm),
                             sub("XRMR", pod((u32)2)), sub("XLRM", cat({pod((u32)0x806), pod((u32)0x807)})), sub("LNAM", pod((u32)0x900)),
                             sub("DATA", floats({0, 0, 0, 0, 0, 0}))}));
    Bytes pprm = floats({245, 1, 214, 0, 0, 0, 0.25f});
    put(pprm, (u32)3);
    Bytes portal = record("REFR", 0, 0x804,
                          cat({sub("NAME", pod((u32)0x20)), sub("XPRM", pprm), sub("XPOD", cat({pod((u32)0x803), pod((u32)0x806)})),
                               sub("DATA", floats({500, 0, 0, 0, 0, 1.5707964f}))}));
    Bytes house = record("REFR", 0, 0x805, cat({sub("NAME", pod((u32)0x100)), sub("DATA", floats({-50, 10, 0, 0, 0, 0}))}));
    Bytes ichildren = group(0x800, esm::GRP_CELL_CHILDREN, group(0x800, esm::GRP_CELL_TEMPORARY, cat({lig_ref, door_ref, room, portal, house})));
    // Interior 0x810: no XCLL (everything from the template), door to the interior door 0x802.
    Bytes icell2 = record("CELL", 0, 0x810, cat({sub("EDID", zs("TestCellar")), sub("DATA", pod((u16)0x1)), sub("LTMP", pod((u32)0x900))}));
    Bytes door2 = record("REFR", 0, 0x811,
                         cat({sub("NAME", pod((u32)0x310)), sub("XTEL", xtel(0x802, {1, 2, 3, 0, 0, 0}, 0)), sub("DATA", floats({0, 0, 0, 0, 0, 0}))}));
    Bytes ichildren2 = group(0x810, esm::GRP_CELL_CHILDREN, group(0x810, esm::GRP_CELL_TEMPORARY, door2));
    Bytes cells = group(label_tag("CELL"), 0,
                        group(0, esm::GRP_INTERIOR_BLOCK, group(0, esm::GRP_INTERIOR_SUBBLOCK, cat({icell, ichildren, icell2, ichildren2}))));
    return cat({tes4(esm::REC_MASTER, {}), stat, door, ligh, lgtm, wgroup, cells});
}

static const world::Payload *find_payload(const std::vector<world::Payload> &v, u64 key) {
    for (const auto &p : v) if (p.key == key) return &p;
    return nullptr;
}

static void test_interiors() {
    esm::LoadOrder lo;
    lo.add_bytes("Base.esm", make_plugin());
    std::string err;
    CHECK(lo.build(&err));
    auto list = cell::list_interiors(lo);
    CHECK(list.size() == 2);
    cell::InteriorOptions opt;
    opt.edids = {"testinn", "TestCellar", "NoSuchCell"};
    cell::InteriorResult res;
    CHECK(cell::convert_interiors(lo, opt, res, &err));
    CHECK(res.cells.size() == 2);
    CHECK(res.missing.size() == 1 && res.missing[0] == "NoSuchCell");
    CHECK(res.payloads.size() == 5);  // 2 x (OSKC + OSKX) + the v1.4 interior water table (OSKQ, world 0)
    CHECK(find_payload(res.payloads, osk_water_table_key(0)) != nullptr);
    const u64 k1 = osk_synth_key(OSK_ASSET_CELL, 0, 0x800, 0), k2 = osk_synth_key(OSK_ASSET_CELL, 0, 0x810, 0);
    const world::Payload *c1 = find_payload(res.payloads, k1), *x1 = find_payload(res.payloads, cell::cell_ext_key(k1));
    const world::Payload *c2 = find_payload(res.payloads, k2), *x2 = find_payload(res.payloads, cell::cell_ext_key(k2));
    CHECK(c1 && x1 && c2 && x2);
    if (!c1 || !x1 || !c2 || !x2) return;
    CHECK(cell::cell_ext_key(k1) == osk_synth_key(OSK_ASSET_RECORDS, OSK_CELLX_KIND, (u32)k1, (u32)(k1 >> 32)));
    CHECK(c1->type == OSK_ASSET_CELL && x1->type == OSK_ASSET_RECORDS);

    const OskCellHeader *h = (const OskCellHeader *)c1->bytes.data();
    CHECK(h->magic == OSK_CELL_MAGIC && h->form_id == 0x800 && h->world_form_id == 0);
    CHECK(h->flags == (OSK_CELLF_INTERIOR | OSK_CELLF_HAS_EXT));
    CHECK(h->ref_count == 5 && h->light_count == 1 && h->mesh_count == 2);  // house + door meshes
    CHECK(std::string(h->editor_id) == "TestInn");
    // ambient inherited from the template (bit 0x1), directional from the cell
    CHECK(h->ambient[0] == 100 && h->ambient[1] == 110 && h->ambient[2] == 120);
    CHECK(h->directional[0] == 40 && h->directional[2] == 60);
    CHECK_NEAR(h->fog_near, 64.f, 0);
    CHECK_NEAR(h->fog_far, 4000.f, 0);
    CHECK(h->lighting_template == 0x900);
    const OskCellLight *cl = (const OskCellLight *)(c1->bytes.data() + h->light_offset);
    CHECK(cl->form_id == 0x801 && cl->radius == 812.f && cl->color[0] == 200 && cl->color[3] == 0x09);  // base 300 + XRDS 512
    CHECK_NEAR(cl->fade, 0.75f, 1e-6);  // base 0.5 + XLIG 0.25

    const OskCellExtHeader *x = (const OskCellExtHeader *)x1->bytes.data();
    CHECK(x->magic == OSK_CELLX_MAGIC && x->version == OSK_CELLX_VERSION && x->cell_key == k1 && x->flags == h->flags);
    CHECK(x->acoustic_space == 0x123 && x->cell_data_flags == 0x1);
    const OskCellLighting &L = x->lighting;
    CHECK(L.source == (OSK_LIGHTING_SRC_XCLL | OSK_LIGHTING_SRC_TEMPLATE) && L.inherit_flags == 0x1 && L.template_form_id == 0x900);
    CHECK(L.dalc[0][0] == 200);  // ambient group includes directional ambient (from LGTM DALC)
    CHECK_NEAR(L.directional_rot[0], 45.0 * M_PI / 180.0, 1e-5);
    CHECK_NEAR(L.directional_rot[1], M_PI, 1e-5);
    CHECK_NEAR(L.fog_clip, 5000.f, 0);
    CHECK_NEAR(L.fog_max, 0.5f, 0);
    CHECK_NEAR(L.light_fade_end, 200.f, 0);
    CHECK(L.fog_far_color[0] == 11);
    // doors
    CHECK(x->door_count == 1);
    const OskDoorLink *dl = (const OskDoorLink *)(x1->bytes.data() + x->door_offset);
    CHECK(dl->ref_form_id == 0x802 && dl->dest_door_form_id == 0x701 && dl->dest_cell_form_id == 0xD74);
    CHECK(dl->flags == (OSK_DOORLINK_NO_ALARM | OSK_DOORLINK_LOCKED | OSK_DOORLINK_DEST_PERSISTENT_CELL));
    CHECK(dl->dest_world_form_id == 0x3C && dl->dest_grid_x == 2 && dl->dest_grid_y == 0);
    CHECK(dl->dest_cell_key == osk_synth_key(OSK_ASSET_CELL, 0x3C, 2, 0));
    CHECK_NEAR(dl->dest_rot[2], 3.f, 0);
    const OskCellRef *refs = (const OskCellRef *)(c1->bytes.data() + h->ref_offset);
    CHECK(refs[dl->ref_index].form_id == 0x802 && (refs[dl->ref_index].flags & OSK_REFF_DOOR));
    // light ext
    CHECK(x->light_count == 1);
    const OskCellLightExt *le = (const OskCellLightExt *)(x1->bytes.data() + x->light_offset);
    CHECK(le->form_id == 0x801 && le->flags == 0x1009 && le->base_radius == 300.f && le->falloff_exponent == 1.5f);
    CHECK_NEAR(le->fade, 0.75f, 1e-6);  // FNAM 0.5 + XLIG fade offset 0.25
    CHECK(le->fov_offset == 5.f && le->end_distance_cap == 900.f && refs[le->ref_index].form_id == 0x801);
    // rooms / portals
    CHECK(x->prim_count == 2 && x->list_count == 2);
    const OskCellPrim *pr = (const OskCellPrim *)(x1->bytes.data() + x->prim_offset);
    const u32 *lst = (const u32 *)(x1->bytes.data() + x->list_offset);
    CHECK(pr[0].kind == OSK_PRIM_ROOM && pr[0].ref_form_id == 0x803 && pr[0].prim_type == 1 && pr[0].link_b == 2);
    CHECK(lst[pr[0].link_a] == 0x806 && lst[pr[0].link_a + 1] == 0x807 && pr[0].aux == 0x900);
    CHECK(pr[0].extents[0] == 704.f && pr[0].extents[2] == 720.f);
    CHECK(pr[1].kind == OSK_PRIM_PORTAL && pr[1].link_a == 0x803 && pr[1].link_b == 0x806 && pr[1].prim_type == 3);
    CHECK_NEAR(pr[1].world[3], 500.f, 0);
    CHECK((refs[pr[0].ref_index].flags & OSK_REFF_MARKER) != 0);

    // full template inheritance (no XCLL)
    const OskCellExtHeader *xb = (const OskCellExtHeader *)x2->bytes.data();
    CHECK(xb->lighting.source == OSK_LIGHTING_SRC_TEMPLATE || xb->lighting.source == 0);
    CHECK(xb->lighting.ambient[0] == 100 && xb->lighting.directional[0] == 1 && xb->lighting.fog_far == 3000.f);
    CHECK(xb->lighting.inherit_flags == 0 && xb->lighting.dalc[0][0] == 200);
    CHECK(xb->door_count == 1);
    const OskDoorLink *dl2 = (const OskDoorLink *)(x2->bytes.data() + xb->door_offset);
    CHECK(dl2->dest_cell_key == k1 && (dl2->flags & OSK_DOORLINK_DEST_INTERIOR) && dl2->dest_cell_form_id == 0x800);
    // entry point of the inn: its door's partner (0x701) points back to 0x802
    CHECK(res.cells[0].form_id == 0x800 && res.cells[0].has_entry && res.cells[0].entry_pos[0] == 10.f);

    // exterior side: the world cell (2,0) gets the reverse link
    world::Options wo;
    wo.min_x = 2; wo.max_x = 2; wo.min_y = 0; wo.max_y = 0;
    wo.euler_check = false;
    world::Result wr;
    CHECK(world::convert_world(lo, wo, wr, &err));
    const u64 ek = osk_synth_key(OSK_ASSET_CELL, 0x3C, 2, 0);
    const world::Payload *ec = find_payload(wr.payloads, ek), *ex = find_payload(wr.payloads, cell::cell_ext_key(ek));
    CHECK(ec && ex);
    if (ec && ex) {
        CHECK((((const OskCellHeader *)ec->bytes.data())->flags & OSK_CELLF_HAS_EXT) != 0);
        const OskCellExtHeader *eh = (const OskCellExtHeader *)ex->bytes.data();
        CHECK(eh->door_count == 1 && eh->lighting.source == OSK_LIGHTING_SRC_NONE);
        const OskDoorLink *el = (const OskDoorLink *)(ex->bytes.data() + eh->door_offset);
        CHECK(el->ref_form_id == 0x701 && el->dest_cell_key == k1 && el->flags == OSK_DOORLINK_DEST_INTERIOR);
    }
}

// ---------------- records ----------------
static Bytes make_records_plugin(bool localized) {
    auto full = [&](const char *s, u32 id) { return localized ? sub("FULL", pod(id)) : sub("FULL", zs(s)); };
    Bytes gmst = group(label_tag("GMST"), 0,
                       cat({record("GMST", 0, 0x10, cat({sub("EDID", zs("fTestSpeed")), sub("DATA", pod(1.5f))})),
                            record("GMST", 0, 0x11, cat({sub("EDID", zs("iTestCount")), sub("DATA", pod((s32)-3))})),
                            record("GMST", 0, 0x12, cat({sub("EDID", zs("sTestName")), sub("DATA", localized ? pod((u32)5) : zs("Hello"))}))}));
    Bytes kywd = group(label_tag("KYWD"), 0, record("KYWD", 0, 0x20, sub("EDID", zs("WeapTypeSword"))));
    Bytes data;
    put(data, (u32)25); put(data, 9.f); put(data, (u16)7);
    Bytes dnam(100, 0);
    dnam[0] = 1;
    f32 sp = 1.25f, reach = 0.75f, stag = 0.5f;
    s32 skill = 6;
    std::memcpy(&dnam[4], &sp, 4); std::memcpy(&dnam[8], &reach, 4); std::memcpy(&dnam[76], &skill, 4); std::memcpy(&dnam[96], &stag, 4);
    Bytes crdt;
    put(crdt, (u16)3); put(crdt, (u16)0); put(crdt, 1.f); put(crdt, (u32)0); put(crdt, (u32)0);
    Bytes weap = group(label_tag("WEAP"), 0,
                       record("WEAP", 0, 0x30,
                              cat({sub("EDID", zs("TestSword")), full("Test Sword", 1), sub("MODL", zs("Weapons\\Iron\\LongSword.nif")),
                                   sub("KSIZ", pod((u32)1)), sub("KWDA", pod((u32)0x20)), sub("DATA", data), sub("DNAM", dnam), sub("CRDT", crdt)}),
                              /*compress=*/true));
    Bytes rdata(128, 0);
    f32 h = 1.03f, carry = 300.f;
    std::memcpy(&rdata[16], &h, 4); std::memcpy(&rdata[20], &h, 4); std::memcpy(&rdata[48], &carry, 4);
    Bytes race = group(label_tag("RACE"), 0,
                       record("RACE", 0, 0x40,
                              cat({sub("EDID", zs("TestRace")), full("Tester", 2), sub("DATA", rdata), sub("WKMV", pod((u32)0x41)),
                                   sub("MNAM", {}), sub("ANAM", zs("Actors\\Character\\Character Assets\\skeleton.nif")),
                                   sub("FNAM", {}), sub("ANAM", zs("Actors\\Character\\Character Assets Female\\skeleton_female.nif")),
                                   sub("NAM0", {}), sub("MNAM", {}), sub("ANAM", zs("not a skeleton"))})));
    Bytes movt = group(label_tag("MOVT"), 0, record("MOVT", 0, 0x41, cat({sub("EDID", zs("TestWalk")), sub("MNAM", zs("Walk")),
                                                                          sub("SPED", floats({1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11}))})));
    Bytes fact = group(label_tag("FACT"), 0, record("FACT", 0, 0x50, cat({sub("EDID", zs("TestFaction")), sub("DATA", pod((u32)1)),
                                                                          sub("XNAM", cat({pod((u32)0x50), pod((s32)10), pod((u32)2)}))})));
    Bytes acbs(24, 0);
    acbs[0] = 0x01;                      // female
    s16 lvl = 12;
    std::memcpy(&acbs[8], &lvl, 2);
    Bytes snam = cat({pod((u32)0x50), Bytes{(u8)(s8)-1, 0, 0, 0}});
    Bytes npc = group(label_tag("NPC_"), 0,
                      record("NPC_", 0, 0x60,
                             cat({sub("EDID", zs("TestNpc")), full("Testa", localized ? 999 : 3), sub("ACBS", acbs), sub("RNAM", pod((u32)0x40)),
                                  sub("SNAM", snam), sub("CNTO", cat({pod((u32)0x30), pod((s32)2)})),
                                  sub("CNTO", cat({pod((u32)0x999), pod((s32)1)})),  // unresolved on purpose
                                  sub("NAM6", pod(1.1f))})));
    Bytes lvlo;
    put(lvlo, (u16)5); put(lvlo, (u16)0); put(lvlo, (u32)0x30); put(lvlo, (u16)1); put(lvlo, (u16)0);
    Bytes lvli = group(label_tag("LVLI"), 0, record("LVLI", 0, 0x70, cat({sub("EDID", zs("TestList")), sub("LVLD", {25}), sub("LVLF", {1}),
                                                                          sub("LLCT", {1}), sub("LVLO", lvlo)})));
    return cat({tes4(esm::REC_MASTER | (localized ? esm::REC_LOCALIZED : 0), {}), gmst, kywd, movt, race, fact, npc, weap, lvli});
}

static const u8 *table(const rec::Result &r, const char (&t)[5]) {
    for (const auto &p : r.payloads) if (p.key == rec::table_key(tag(t))) return p.bytes.data();
    return nullptr;
}
static const char *pstr(const rec::Result &r, u32 off) {
    const u8 *p = table(r, "STRP");
    return (const char *)p + ((const OskRecTableHeader *)p)->rows_offset + off;
}

static void test_records() {
    esm::LoadOrder lo;
    lo.add_bytes("Rec.esm", make_records_plugin(false));
    std::string err;
    CHECK(lo.build(&err));
    rec::Options opt;
    rec::Result res;
    CHECK(rec::convert_records(lo, nullptr, opt, res, &err));
    CHECK(res.unresolved_refs == 1 && res.string_failures == 0);
    CHECK(res.counts["WEAP"] == 1 && res.counts["NPC_"] == 1 && res.counts["GMST"] == 3 && res.counts["FDIR"] == 10);

    const u8 *gm = table(res, "GMST");
    CHECK(gm && ((const OskRecTableHeader *)gm)->key_kind == OSK_REC_KEY_EDID_HASH);
    const OskRecGmst *g = (const OskRecGmst *)osk_rec_find(gm, osk_rec_edid_hash("FTESTSPEED"));
    CHECK(g && g->type == 'f' && g->v.f == 1.5f && g->form_id == 0x10);
    g = (const OskRecGmst *)osk_rec_find(gm, osk_rec_edid_hash("iTestCount"));
    CHECK(g && g->type == 'i' && g->v.i == -3);
    g = (const OskRecGmst *)osk_rec_find(gm, osk_rec_edid_hash("sTestName"));
    CHECK(g && g->type == 's' && std::string(pstr(res, g->v.s)) == "Hello");
    CHECK(osk_rec_find(gm, osk_rec_edid_hash("nope")) == nullptr);

    const u8 *wt = table(res, "WEAP");
    const OskRecWeap *w = (const OskRecWeap *)osk_rec_find(wt, 0x30);
    CHECK(w && std::string(pstr(res, w->item.name)) == "Test Sword" && w->item.value == 25 && w->item.weight == 9.f);
    CHECK(w && std::string(pstr(res, w->item.model)) == "meshes/weapons/iron/longsword.nif" &&
          w->item.model_key == osk_path_key("meshes/weapons/iron/longsword.nif"));
    CHECK(w && w->damage == 7 && w->anim_type == 1 && w->speed == 1.25f && w->reach == 0.75f && w->skill == 6 && w->stagger == 0.5f);
    CHECK(w && w->crit_damage == 3 && w->crit_mult == 1.f);
    CHECK(w && w->item.keywords.count == 1 && osk_rec_list(wt, w->item.keywords, 1)[0] == 0x20);

    const u8 *rt = table(res, "RACE");
    const OskRecRace *r = (const OskRecRace *)osk_rec_find(rt, 0x40);
    CHECK(r && r->height[1] == 1.03f && r->carry_weight == 300.f && r->movt[0] == 0x41);
    CHECK(r && std::string(pstr(res, r->skeleton[0])) == "meshes/actors/character/character assets/skeleton.nif");
    CHECK(r && std::string(pstr(res, r->skeleton[1])) == "meshes/actors/character/character assets female/skeleton_female.nif");

    const u8 *nt = table(res, "NPC_");
    const OskRecNpc *n = (const OskRecNpc *)osk_rec_find(nt, 0x60);
    CHECK(n && std::string(pstr(res, n->name)) == "Testa" && n->race == 0x40 && n->level == 12 && (n->acbs_flags & 1));
    CHECK(n && n->height == 1.1f && n->factions.count == 1 && n->inventory.count == 2);
    if (n) {
        const u32 *f = osk_rec_list(nt, n->factions, 2);
        CHECK(f[0] == 0x50 && (s32)f[1] == -1);
        const u32 *inv = osk_rec_list(nt, n->inventory, 2);
        CHECK(inv[0] == 0x30 && inv[1] == 2 && inv[2] == 0x999);
        CHECK(std::string(pstr(res, n->face_geom)) == "meshes/actors/character/facegendata/facegeom/rec.esm/00000060.nif");
    }
    const OskRecMovt *m = (const OskRecMovt *)osk_rec_find(table(res, "MOVT"), 0x41);
    CHECK(m && m->speed[10] == 11.f && std::string(pstr(res, m->name)) == "Walk");
    const u8 *lt = table(res, "LVLI");
    const OskRecLvl *l = (const OskRecLvl *)osk_rec_find(lt, 0x70);
    CHECK(l && l->chance_none == 25 && l->flags == 1 && l->entries.count == 1);
    if (l) {
        const u32 *e = osk_rec_list(lt, l->entries, 3);
        CHECK(e[0] == 5 && e[1] == 0x30 && e[2] == 1);
    }
    const u8 *ft = table(res, "FACT");
    const OskRecFact *fa = (const OskRecFact *)osk_rec_find(ft, 0x50);
    CHECK(fa && fa->flags == 1 && fa->relations.count == 1 && osk_rec_list(ft, fa->relations, 3)[2] == 2);
    // directories
    const u32 *fd = (const u32 *)osk_rec_find(table(res, "FDIR"), 0x30);
    CHECK(fd && *fd == tag("WEAP"));
    const u32 *hx = (const u32 *)osk_rec_find(table(res, "EDHX"), osk_rec_edid_hash("testnpc"));
    CHECK(hx && *hx == 0x60);
    const u8 *ed = table(res, "EDID"), *es = table(res, "EDST");
    const u32 *eo = (const u32 *)osk_rec_find(ed, 0x70);
    CHECK(eo && std::string((const char *)es + ((const OskRecTableHeader *)es)->rows_offset + *eo) == "TestList");
    // keys strictly ascending in every table
    for (const auto &p : res.payloads) {
        const OskRecTableHeader *th = (const OskRecTableHeader *)p.bytes.data();
        CHECK(th->magic == OSK_RECORDS_MAGIC && th->version == OSK_RECORDS_VERSION);
        if (!th->keys_offset) continue;
        const u32 *k = (const u32 *)(p.bytes.data() + th->keys_offset);
        for (u32 i = 1; i < th->count; i++) CHECK(k[i - 1] < k[i]);
    }

    // localized plugin: one FULL id present, NPC FULL id 999 missing -> one string failure
    esm::LoadOrder lo2;
    lo2.add_bytes("Loc.esm", make_records_plugin(true));
    CHECK(lo2.build(&err));
    Bytes strdata, tabl;
    std::vector<std::pair<u32, std::string>> ss = {{1, "Loc Sword"}, {2, "Loc Race"}, {5, "Loc Setting"}};
    std::vector<std::pair<u32, u32>> dir;
    for (auto &s : ss) { dir.push_back({s.first, (u32)strdata.size()}); Bytes z = zs(s.second); strdata.insert(strdata.end(), z.begin(), z.end()); }
    put(tabl, (u32)dir.size()); put(tabl, (u32)strdata.size());
    for (auto &d : dir) { put(tabl, d.first); put(tabl, d.second); }
    tabl.insert(tabl.end(), strdata.begin(), strdata.end());
    esm::StringTables st;
    CHECK(st.add_table("Loc.esm", tabl.data(), tabl.size(), 0));
    // A Windows copy can have different casing for the Strings folder and the file on a case-sensitive host.
    char data_dir[] = "/tmp/osk-strings-XXXXXX";
    CHECK(mkdtemp(data_dir) != nullptr);
    const std::string strings_dir = std::string(data_dir) + "/strings";
    CHECK(mkdir(strings_dir.c_str(), 0700) == 0);
    const std::string path = strings_dir + "/loc_german.strings";
    FILE *sf = std::fopen(path.c_str(), "wb");
    CHECK(sf != nullptr);
    if (sf) { CHECK(std::fwrite(tabl.data(), 1, tabl.size(), sf) == tabl.size()); std::fclose(sf); }
    esm::StringTables german;
    CHECK(german.load_for_plugin(data_dir, "Loc.esm", "German") == 1);
    CHECK(german.lookup("Loc.esm", 1) == "Loc Sword");
    // A translation in UTF-8 that has a few broken texts: the others stay what they are.
    {
        std::vector<std::string> t = {"\xE4\xB8\xAD\xE6\x96\x87", "\xE5\x89\x91", "\xE7\x9B\xBE", "\xE9\xBE\x99", "\xE5\x9F\x8E", "Iron", "Caf\xE9"};
        Bytes zh, data;
        put(zh, (u32)t.size());
        std::vector<u32> at;
        for (auto &s : t) { at.push_back((u32)data.size()); Bytes z = zs(s); data.insert(data.end(), z.begin(), z.end()); }
        put(zh, (u32)data.size());
        for (u32 i = 0; i < t.size(); i++) { put(zh, i + 1); put(zh, at[i]); }
        zh.insert(zh.end(), data.begin(), data.end());
        const std::string zp = std::string(strings_dir) + "/Loc_Chinese.STRINGS";
        sf = std::fopen(zp.c_str(), "wb");
        CHECK(sf != nullptr);
        if (sf) { CHECK(std::fwrite(zh.data(), 1, zh.size(), sf) == zh.size()); std::fclose(sf); }
        esm::StringTables chinese;
        CHECK(chinese.load_for_plugin(data_dir, "Loc.esm", "Chinese") == 1);  // the Data folder now, not Strings
        CHECK(chinese.lookup("Loc.esm", 1) == t[0] && chinese.lookup("Loc.esm", 6) == "Iron");
        CHECK(chinese.lookup("Loc.esm", 7) == "Caf\xC3\xA9");
        std::remove(zp.c_str());
    }
    std::remove(path.c_str());
    rmdir(strings_dir.c_str());
    rmdir(data_dir);

    rec::Result r2;
    CHECK(rec::convert_records(lo2, &st, opt, r2, &err));
    CHECK(r2.string_failures == 1);
    const OskRecWeap *w2 = (const OskRecWeap *)osk_rec_find(table(r2, "WEAP"), 0x30);
    CHECK(w2 && std::string(pstr(r2, w2->item.name)) == "Loc Sword");
    const OskRecGmst *g2 = (const OskRecGmst *)osk_rec_find(table(r2, "GMST"), osk_rec_edid_hash("sTestName"));
    CHECK(g2 && std::string(pstr(r2, g2->v.s)) == "Loc Setting");
}

// T-P2: osk-records refuses to drop table kinds the existing output pak holds (records_guard.h).
static void write_tables(const std::string &path, const std::vector<u32> &fourccs, bool extra_raw) {
    PakWriter w;
    CHECK(w.open(path, 0xB3000002u));
    for (u32 fc : fourccs) {
        OskRecTableHeader h{};
        h.magic = OSK_RECORDS_MAGIC;
        h.version = OSK_RECORDS_VERSION;
        h.rec_type = fc;
        CHECK(w.add(rec::table_key(fc), OSK_ASSET_RECORDS, &h, sizeof h));
    }
    if (extra_raw) {  // an entry that is not a records table (named by key in the report)
        const u8 junk[8] = {1, 2, 3, 4, 5, 6, 7, 8};
        CHECK(w.add(0x1234ull, OSK_ASSET_RECORDS, junk, sizeof junk));
    }
    CHECK(w.finish());
}

static void test_records_guard() {
    const u32 QUST = OSK_FOURCC('Q', 'U', 'S', 'T'), DIAL = OSK_FOURCC('D', 'I', 'A', 'L'), WEAP = OSK_FOURCC('W', 'E', 'A', 'P');
    char tmpl[] = "/tmp/osk_guard_XXXXXX";
    const char *dir = mkdtemp(tmpl);
    CHECK(dir != nullptr);
    if (!dir) return;
    std::string pak = std::string(dir) + "/records.osk";
    std::set<u64> produced = {rec::table_key(WEAP), rec::table_key(DIAL)};
    auto writes = [&](u64 k) { return produced.count(k) != 0; };
    // no existing output: nothing to protect
    std::string err;
    CHECK(rec::entries_dropped(pak, writes, &err).empty() && err.empty());
    // existing output has QUST (+ a non-table entry) that this run does not produce (--no-keep-existing case)
    write_tables(pak, {WEAP, QUST, DIAL}, true);
    auto d = rec::entries_dropped(pak, writes, &err);
    CHECK(err.empty());
    CHECK(d.size() == 2);
    if (d.size() == 2) {
        CHECK(d[0].fourcc == QUST || d[1].fourcc == QUST);
        std::string desc = rec::describe_dropped(d);
        CHECK(desc.find("QUST") != std::string::npos);
        CHECK(desc.find("key 0x0000000000001234") != std::string::npos);
        CHECK(desc.find("WEAP") == std::string::npos);
    }
    // keep-existing mode (default): every old key is written again -> nothing dropped
    CHECK(rec::entries_dropped(pak, [](u64) { return true; }).empty());
    // the run produces everything the pak holds -> nothing dropped
    produced.insert(rec::table_key(QUST));
    produced.insert(0x1234ull);
    CHECK(rec::entries_dropped(pak, writes).empty());
    // not a pak: reported, nothing listed
    FILE *f = std::fopen(pak.c_str(), "wb");
    if (f) { std::fputs("not a pak", f); std::fclose(f); }
    err.clear();
    CHECK(rec::entries_dropped(pak, writes, &err).empty() && !err.empty());
    std::remove(pak.c_str());
    rmdir(dir);
}

static Bytes ctda_sub(u8 op_flags, f32 cmp_val, u16 func, u32 p1, u32 p2, u32 run_on = 0, u32 ref = 0, s32 p3 = -1) {
    Bytes b(32, 0);
    b[0] = op_flags;
    std::memcpy(&b[4], &cmp_val, 4);
    std::memcpy(&b[8], &func, 2);
    std::memcpy(&b[12], &p1, 4);
    std::memcpy(&b[16], &p2, 4);
    std::memcpy(&b[20], &run_on, 4);
    std::memcpy(&b[24], &ref, 4);
    std::memcpy(&b[28], &p3, 4);
    return sub("CTDA", b);
}

static void test_ctda_packdata_and_formids() {
    // Base.esm (plugin 0) + Addon.esp (plugin 1, master = Base.esm).
    // Local form 0x01001234 in Addon.esp resolves to 0x01001234, whereas master-0 form 0x00000100 resolves to 0x00000100.
    // Put a second master so plugin 1's own index is 0x02 while local index 0x01 remaps to 0x01 and local index 0x02 remaps to 0x02!
    // Even clearer: Base.esm (idx 0), Mid.esm (idx 1), Mod.esp (idx 2, masters = ["Mid.esm"]).
    // In Mod.esp: local 0x00xxxxxx -> Mid.esm (0x01xxxxxx)! Local 0x01xxxxxx -> Mod.esp (0x02xxxxxx)!
    Bytes base = cat({tes4(esm::REC_MASTER, {}),
                      group(label_tag("STAT"), 0, record("STAT", 0, 0x100, sub("EDID", zs("BaseStat"))))});
    Bytes mid = cat({tes4(esm::REC_MASTER, {}),
                     group(label_tag("SPEL"), 0, record("SPEL", 0, 0x200, sub("EDID", zs("MidSpell"))))});
    Bytes mod_ctda_rec = record("PACK", 0, 0x01000800,
                                cat({ctda_sub(0, 1.f, OSK_CF_HAS_SPELL, 0x00000200u, 0),
                                     ctda_sub(0, 1.f, OSK_CF_HAS_PERK, 0x00000201u, 0),
                                     ctda_sub(0, 1.f, OSK_CF_GET_IS_CURRENT_PACKAGE, 0x00000202u, 0),
                                     ctda_sub(0, 1.f, OSK_CF_HAS_MAGIC_EFFECT, 0x00000203u, 0),
                                     ctda_sub(0, 1.f, OSK_CF_GET_REF_TYPE_ALIVE_COUNT, 0x00000204u, 0x00000205u),
                                     ctda_sub(0, 1.f, OSK_CF_IS_LINKED_TO, 0x00000206u, 0x00000207u),
                                     // PACKDATA flag set: param1 = 3 (package data index) MUST NOT be remapped to 0x01000003!
                                     ctda_sub(OSK_COND_F_USE_PACKDATA, 1.f, OSK_CF_GET_DISTANCE, 3u, 0),
                                     ctda_sub(OSK_COND_F_USE_PACKDATA, 1.f, OSK_CF_HAS_SPELL, 2u, 0)}));
    Bytes mod = cat({tes4(0, {"Mid.esm"}), group(label_tag("PACK"), 0, mod_ctda_rec)});

    esm::LoadOrder lo;
    std::string err;
    CHECK(lo.add_bytes("Base.esm", std::move(base), &err));
    CHECK(lo.add_bytes("Mid.esm", std::move(mid), &err));
    CHECK(lo.add_bytes("Mod.esp", std::move(mod), &err));
    CHECK(lo.build(&err));
    const esm::Record *pr = lo.winner(0x02000800u);
    CHECK(pr != nullptr);
    if (!pr) return;
    esm::RecordData d;
    CHECK(lo.read(*pr, d));
    std::vector<OskRecCond> conds;
    for (const auto &s : d.subs()) {
        if (s.type != esm::tag("CTDA")) continue;
        OskRecCond c{};
        CHECK(rec::ctda_to_cond(lo, *pr, s, c));
        conds.push_back(c);
    }
    CHECK(conds.size() == 8);
    if (conds.size() == 8) {
        CHECK(conds[0].param1 == 0x01000200u);  // HasSpell remapped to Mid.esm (0x01)
        CHECK(conds[1].param1 == 0x01000201u);  // HasPerk remapped
        CHECK(conds[2].param1 == 0x01000202u);  // GetIsCurrentPackage remapped
        CHECK(conds[3].param1 == 0x01000203u);  // HasMagicEffect remapped
        CHECK(conds[4].param1 == 0x01000204u && conds[4].param2 == 0x01000205u);  // GetRefTypeAliveCount
        CHECK(conds[5].param1 == 0x01000206u && conds[5].param2 == 0x01000207u);  // IsLinkedTo
        CHECK(conds[6].param1 == 3u);           // PACKDATA: NOT remapped
        CHECK(conds[7].param1 == 2u);           // PACKDATA: NOT remapped
    }
}

static void test_quest_alfe_and_nonpersist_refs() {
    Bytes stat = group(label_tag("STAT"), 0, record("STAT", 0, 0x100, sub("EDID", zs("Chest"))));
    Bytes keym = group(label_tag("KEYM"), 0, record("KEYM", 0, 0x101, sub("EDID", zs("ChestKey"))));
    Bytes kywd = group(label_tag("KYWD"), 0, record("KYWD", 0, 0x102, sub("EDID", zs("LinkKw"))));
    Bytes xloc(20, 0);
    xloc[0] = 50;  // Adept lock
    u32 key_id = 0x101u;
    std::memcpy(&xloc[4], &key_id, 4);
    xloc[8] = 0x04;
    Bytes xesp(8, 0);
    u32 par_id = 0x501u;
    std::memcpy(&xesp[0], &par_id, 4);
    xesp[4] = 1;  // opposite
    Bytes xlkr = cat({pod((u32)0x102u), pod((u32)0x501u)});

    // Non-persistent REFRs with XESP, XLKR, XLOC (no REC_PERSISTENT, no VMAD)
    Bytes icell = record("CELL", 0, 0x500, cat({sub("EDID", zs("LockCell")), sub("DATA", pod((u16)1))}));
    Bytes r_par = record("REFR", esm::REC_PERSISTENT, 0x501,
                         cat({sub("NAME", pod((u32)0x100)), sub("DATA", floats({0, 0, 0, 0, 0, 0}))}));
    Bytes r_xesp = record("REFR", 0, 0x502,
                          cat({sub("NAME", pod((u32)0x100)), sub("XESP", xesp), sub("DATA", floats({1, 0, 0, 0, 0, 0}))}));
    Bytes r_xlkr = record("REFR", 0, 0x503,
                          cat({sub("NAME", pod((u32)0x100)), sub("XLKR", xlkr), sub("XATR", pod((u32)0x501u)), sub("DATA", floats({2, 0, 0, 0, 0, 0}))}));
    Bytes r_xloc = record("REFR", 0, 0x504,
                          cat({sub("NAME", pod((u32)0x100)), sub("XLOC", xloc), sub("DATA", floats({3, 0, 0, 0, 0, 0}))}));
    Bytes ich = group(0x500, esm::GRP_CELL_CHILDREN,
                      cat({group(0x500, esm::GRP_CELL_PERSISTENT, r_par),
                           group(0x500, esm::GRP_CELL_TEMPORARY, cat({r_xesp, r_xlkr, r_xloc}))}));
    Bytes cells = group(label_tag("CELL"), 0, group(0, esm::GRP_INTERIOR_BLOCK, group(0, esm::GRP_INTERIOR_SUBBLOCK, cat({icell, ich}))));

    // Quest with:
    // - Alias 0 (REF): ALFE only -> OSK_QFILL_FROM_EVENT
    // - Alias 1 (LOC): ALFE + ALFL -> OSK_QFILL_SPECIFIC_LOC (ALFE must NOT overwrite ALFL)
    // - Alias 2 (REF): ALFE + ALFR -> OSK_QFILL_FORCED_REF
    Bytes alfe_data = {'R', '1', 0, 0};
    Bytes q_rec = record("QUST", 0, 0x600,
                         cat({sub("EDID", zs("AlfeQ")),
                              sub("ALST", pod((u32)0)), sub("ALFE", alfe_data), sub("ALED", Bytes{}),
                              sub("ALLS", pod((u32)1)), sub("ALFE", alfe_data), sub("ALFL", pod((u32)0x700)), sub("ALED", Bytes{}),
                              sub("ALST", pod((u32)2)), sub("ALFE", alfe_data), sub("ALFR", pod((u32)0x501)), sub("ALED", Bytes{})}));
    Bytes qusts = group(label_tag("QUST"), 0, q_rec);
    Bytes plg = cat({tes4(esm::REC_MASTER, {}), stat, keym, kywd, cells, qusts});

    esm::LoadOrder lo;
    std::string err;
    CHECK(lo.add_bytes("Base.esm", std::move(plg), &err) && lo.build(&err));

    // Check decode_ref preserves XLOC + XLKR
    cell::BaseCache bases(lo);
    {
        const esm::Record *rl = lo.winner(0x504);
        esm::RecordData d;
        CHECK(rl && lo.read(*rl, d));
        cell::RefOut ro;
        CHECK(cell::decode_ref(lo, *rl, d, bases, ro));
        CHECK(ro.locked && ro.lock_level == 50 && ro.lock_key == 0x101u && ro.lock_flags == 0x04);
    }
    {
        const esm::Record *rk = lo.winner(0x503);
        esm::RecordData d;
        CHECK(rk && lo.read(*rk, d));
        cell::RefOut ro;
        CHECK(cell::decode_ref(lo, *rk, d, bases, ro));
        CHECK(ro.linked_refs.size() == 1 && ro.linked_refs[0].first == 0x102u && ro.linked_refs[0].second == 0x501u);
    }

    // Check convert_records (convert_quest_tables) preserves ALFE / explicit fills and non-persistent XESP / XLKR / XLOC in REFL
    rec::Options ro;
    rec::Result rr;
    CHECK(rec::convert_records(lo, nullptr, ro, rr, &err));
    const world::Payload *pq = find_payload(rr.payloads, osk_synth_key(OSK_ASSET_RECORDS, OSK_REC_KIND_TABLE, esm::tag("QUST"), 0));
    const world::Payload *pr = find_payload(rr.payloads, osk_synth_key(OSK_ASSET_RECORDS, OSK_REC_KIND_TABLE, esm::tag("REFL"), 0));
    CHECK(pq && pr);
    if (pq) {
        const auto *q = (const OskRecQust *)osk_rec_find(pq->bytes.data(), 0x600u);
        CHECK(q && q->aliases.count == 3);
        if (q && q->aliases.count == 3) {
            const auto *al = (const OskRecQuestAlias *)osk_rec_list(pq->bytes.data(), q->aliases, 16);
            CHECK(al[0].fill == OSK_QFILL_FROM_EVENT);
            CHECK(al[1].fill == OSK_QFILL_SPECIFIC_LOC && al[1].resolved == 0x700u);
            CHECK(al[2].fill == OSK_QFILL_FORCED_REF && al[2].resolved == 0x501u);
        }
    }
    if (pr) {
        const auto *l_xesp = (const OskRecRefLoc *)osk_rec_find(pr->bytes.data(), 0x502u);
        const auto *l_xlkr = (const OskRecRefLoc *)osk_rec_find(pr->bytes.data(), 0x503u);
        const auto *l_xloc = (const OskRecRefLoc *)osk_rec_find(pr->bytes.data(), 0x504u);
        CHECK(l_xesp && l_xesp->enable_parent == 0x501u && l_xesp->enable_flags == 1u);
        CHECK(l_xlkr && l_xlkr->linked.count == 1);
        CHECK(l_xloc && (l_xloc->flags & 0x00004000u) != 0);
    }
    // XATR: what a machine carries
    const world::Payload *pa = find_payload(rr.payloads, osk_synth_key(OSK_ASSET_RECORDS, OSK_REC_KIND_TABLE, esm::tag("XATR"), 0));
    CHECK(pa != nullptr);
    if (pa) {
        const u32 *on = (const u32 *)osk_rec_find(pa->bytes.data(), 0x503u);
        CHECK(on && *on == 0x501u && !osk_rec_find(pa->bytes.data(), 0x502u));
    }
}

// (boxed: the box in the record holds the first so many corners only)
static Bytes make_nvnm(u32 cell_id, const std::vector<std::array<f32, 3>> &verts,
                       const std::vector<std::array<u16, 3>> &tris, size_t boxed = SIZE_MAX) {
    Bytes b;
    put(b, (u32)12);      // version
    put(b, (u32)0);       // crc
    put(b, (u32)0);       // world (0 = interior)
    put(b, cell_id);      // parent cell
    put(b, (u32)verts.size());
    for (const auto &v : verts) { put(b, v[0]); put(b, v[1]); put(b, v[2]); }
    put(b, (u32)tris.size());
    for (const auto &t : tris) {
        put(b, t[0]); put(b, t[1]); put(b, t[2]);
        put(b, (u16)0xFFFFu); put(b, (u16)0xFFFFu); put(b, (u16)0xFFFFu);
        put(b, (u16)0); put(b, (u16)0);
    }
    put(b, (u32)0);  // nlinks
    put(b, (u32)0);  // ndoors
    put(b, (u32)0);  // ncover
    f32 mn[3] = {1e30f, 1e30f, 1e30f}, mx[3] = {-1e30f, -1e30f, -1e30f};
    for (size_t i = 0; i < verts.size() && i < boxed; i++)
        for (int k = 0; k < 3; k++) { mn[k] = std::min(mn[k], verts[i][k]); mx[k] = std::max(mx[k], verts[i][k]); }
    put(b, (u32)1);  // grid divisor (1x1 grid)
    put(b, mx[0] - mn[0]); put(b, mx[1] - mn[1]);
    put(b, mn[0]); put(b, mn[1]); put(b, mn[2]);
    put(b, mx[0]); put(b, mx[1]); put(b, mx[2]);
    put(b, (u32)0);  // 1 grid cell with 0 tris
    if (b.size() <= 0xFFFFu) return sub("NVNM", b);
    Bytes r = sub("XXXX", pod((u32)b.size()));
    r.insert(r.end(), {'N', 'V', 'N', 'M', 0, 0});
    r.insert(r.end(), b.begin(), b.end());
    return r;
}

static void test_navmesh_edge_cases() {
    // Case 1: degenerate strip with mx[0] == mn[0] (gw == 1) and gh > 512 (long Y span) must NOT divide by zero / NaN!
    Bytes icell1 = record("CELL", 0, 0x900, cat({sub("EDID", zs("ThinNavCell")), sub("DATA", pod((u16)1))}));
    Bytes nav1 = record("NAVM", 0, 0x901, make_nvnm(0x900, {{0.f, 0.f, 0.f}, {0.f, 200000.f, 0.f}, {0.f, 100000.f, 10.f}}, {{0, 1, 2}}));
    Bytes ch1 = group(0x900, esm::GRP_CELL_CHILDREN, group(0x900, esm::GRP_CELL_TEMPORARY, nav1));

    // Case 2: u16 vertex index > 32767 (33000 vertices) must convert without s16 sign-extension overflow!
    Bytes icell2 = record("CELL", 0, 0x910, cat({sub("EDID", zs("BigNavCell")), sub("DATA", pod((u16)1))}));
    std::vector<std::array<f32, 3>> big_verts(33000, {0.f, 0.f, 0.f});
    big_verts[32997] = {0.f, 0.f, 0.f};
    big_verts[32998] = {100.f, 0.f, 0.f};
    big_verts[32999] = {0.f, 100.f, 0.f};
    Bytes nav2 = record("NAVM", 0, 0x911, make_nvnm(0x910, big_verts, {{32997, 32998, 32999}}));
    Bytes ch2 = group(0x910, esm::GRP_CELL_CHILDREN, group(0x910, esm::GRP_CELL_TEMPORARY, nav2));

    // Case 3: a corner no triangle uses, far outside the box (Ustengrav01 and 32 more in Skyrim.esm): the mesh counts, the
    // corner stretches nothing. One a triangle does use there: the record is not what we take it for.
    Bytes icell3 = record("CELL", 0, 0x920, cat({sub("EDID", zs("StrayNavCell")), sub("DATA", pod((u16)1))}));
    Bytes nav3 = record("NAVM", 0, 0x921, make_nvnm(0x920, {{0.f, 0.f, 0.f}, {100.f, 0.f, 0.f}, {0.f, 100.f, 0.f}, {1.07e8f, 0.f, 0.f}}, {{0, 1, 2}}, 3));
    Bytes ch3 = group(0x920, esm::GRP_CELL_CHILDREN, group(0x920, esm::GRP_CELL_TEMPORARY, nav3));
    Bytes icell4 = record("CELL", 0, 0x930, cat({sub("EDID", zs("WrongNavCell")), sub("DATA", pod((u16)1))}));
    Bytes nav4 = record("NAVM", 0, 0x931, make_nvnm(0x930, {{0.f, 0.f, 0.f}, {100.f, 0.f, 0.f}, {0.f, 100.f, 0.f}, {1.07e8f, 0.f, 0.f}}, {{0, 1, 3}}, 3));
    Bytes ch4 = group(0x930, esm::GRP_CELL_CHILDREN, group(0x930, esm::GRP_CELL_TEMPORARY, nav4));

    Bytes cells = group(label_tag("CELL"), 0,
                        group(0, esm::GRP_INTERIOR_BLOCK,
                              group(0, esm::GRP_INTERIOR_SUBBLOCK, cat({icell1, ch1, icell2, ch2, icell3, ch3, icell4, ch4}))));
    Bytes plg = cat({tes4(esm::REC_MASTER, {}), cells});

    esm::LoadOrder lo;
    std::string err;
    CHECK(lo.add_bytes("Base.esm", std::move(plg), &err) && lo.build(&err));
    nav::Options opt;
    opt.interior_cells = {0x900u, 0x910u, 0x920u, 0x930u};
    opt.door_interiors = false;
    std::vector<nav::Payload> out;
    nav::Stats st;
    std::string rep;
    CHECK(nav::convert(lo, opt, out, st, rep, &err));
    CHECK(st.navms == 3 && st.navm_parse_fail == 1);
    int stray = 0;
    for (const auto &p : out) {
        const auto *h = (const OskNavHeader *)p.bytes.data();
        if (h->cell == 0x920u) { stray++; CHECK(h->tri_count == 1 && h->bmax[0] == 100.f && h->bmax[1] == 100.f); }
        if (h->cell == 0x930u) CHECK(h->tri_count == 0);
        CHECK(std::isfinite(h->grid_cell) && h->grid_cell > 0.f);
        if (h->cell == 0x900u) CHECK(h->grid_w == 1 && h->grid_h == 512);
        if (h->cell == 0x910u) {
            CHECK(h->vert_count == 33000 && h->tri_count == 1);
            const auto *t = (const OskNavTri *)(p.bytes.data() + h->tris_offset);
            CHECK(t->v[0] == 32997 && t->v[1] == 32998 && t->v[2] == 32999);
        }
    }
    CHECK(stray == 1);
}

int main() {
    test_interiors();
    test_records();
    test_records_guard();
    test_ctda_packdata_and_formids();
    test_quest_alfe_and_nonpersist_refs();
    test_navmesh_edge_cases();
    std::printf("oskc_records_test: %d checks, %d failures\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
