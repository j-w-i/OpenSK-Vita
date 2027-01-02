// Every subrecord the offline compiler decodes, one explicit check each.
//
// A check is a predicate on the decoded field plus the (record, subrecord) it belongs to. The runner proves both
// directions: the predicate holds for the whole fixture, and it stops holding once that one subrecord is left out of the
// fixture - which is what the converter sees when the branch that parses it is deleted. A check that cannot fail is
// therefore itself a test failure, and the printed count is a count of subrecords that are really decoded.
// Synthetic records only (tests/oskc_world_builders.h); never Bethesda data.
#include "oskc_world_builders.h"

#include "quest_records.h"
#include "ai_records.h"
#include "cell_build.h"
#include "cell_interior.h"
#include "combatsnd_build.h"
#include "env_convert.h"
#include "landscape_convert.h"
#include "navmesh_convert.h"
#include "records_convert.h"
#include "sound_records.h"
#include "soundscape_convert.h"
#include "subrec_records.h"
#include "terrain_convert.h"
#include "ui_records.h"
#include "world_convert.h"

#include <osk/combatsnd.h>
#include <osk/env.h>
#include <osk/hash.h>
#include <osk/landscape.h>
#include <osk/navmesh.h>
#include <osk/soundscape.h>
#include <osk/actors.h>
#include <osk/actor_values.h>
#include <osk/records_ai.h>
#include <osk/records_dialogue.h>
#include <osk/records_ext.h>
#include <osk/records_dobj.h>
#include <osk/records_magic.h>
#include <osk/records_parity.h>
#include <osk/records_quest.h>
#include <osk/records_subrec.h>
#include <osk/records_ui.h>

#include <array>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <type_traits>

using namespace osk;

// ---------------- fixture building ----------------
static thread_local u32 t_drop_rec, t_drop_sub;  // the subrecord the current fixture is built without
static thread_local std::set<std::pair<u32, u32>> t_built;  // what the full fixture holds

struct Sub { u32 type; Bytes data; };
static Sub S(const char (&t)[5], Bytes b = {}) { return {tag(t), std::move(b)}; }
static Sub S(const char (&t)[5], const char *text) { return {tag(t), zs(text)}; }

static Bytes pack() { return {}; }
template <typename A, typename... R> static Bytes pack(A a, R... r) {  // little-endian fields, by their C++ type
    static_assert(!std::is_same<A, double>::value, "use an f32 literal");
    Bytes b;
    put(b, a);
    const Bytes rest = pack(r...);
    b.insert(b.end(), rest.begin(), rest.end());
    return b;
}
static u8 b8(int v) { return (u8)v; }
static u16 h16(int v) { return (u16)v; }

// A record without its group, and one in a top-level group of its own.
static Bytes raw(const char (&type)[5], u32 form, std::initializer_list<Sub> subs, u32 flags = 0) {
    Bytes body;
    for (const Sub &s : subs) {
        if (!t_drop_rec) t_built.insert({tag(type), s.type});
        if (t_drop_rec == tag(type) && t_drop_sub == s.type) continue;
        put(body, s.type);
        put(body, (u16)s.data.size());
        body.insert(body.end(), s.data.begin(), s.data.end());
    }
    return record(type, flags, form, body);
}
static Bytes grp(const char (&type)[5], u32 form, std::initializer_list<Sub> subs, u32 flags = 0) {
    return group(tag(type), 0, raw(type, form, subs, flags));
}

static Bytes vmad(const std::string &script) {  // one script without properties
    Bytes b = pack((s16)5, (s16)2, (u16)1, (u16)script.size());
    b.insert(b.end(), script.begin(), script.end());
    b.insert(b.end(), 3, 0);  // status, property count
    return b;
}
// Conditions are told apart by their comparison value.
static Bytes ctda(f32 value, u16 func = 72, u32 p1 = 7, u8 type = 0) {
    return pack(type, b8(0), h16(0), value, func, h16(0), p1, 0u, 0u, 0u, -1);
}
static Bytes efit(f32 magnitude, u32 area, u32 duration) { return pack(magnitude, area, duration); }
static Bytes alt_tex(const char *node, u32 txst, u32 index) {
    Bytes b = pack(1u, (u32)std::strlen(node));
    b.insert(b.end(), node, node + std::strlen(node));
    return cat({b, pack(txst, index)});
}

// ---------------- checks ----------------
struct Case { const char *rec; u32 rec_tag, sub_tag; bool (*ok)(); const char *text; int line; };
#define T(rec, sub, ...) {rec, tag(rec), tag(sub), [] { return (bool)(__VA_ARGS__); }, #__VA_ARGS__, __LINE__}

static std::mutex g_mutex;
static std::set<std::pair<u32, u32>> g_pairs, g_built;

static bool load(esm::LoadOrder &lo, const Bytes &groups) {
    std::string err;
    return lo.add_bytes("Subrec.esm", cat({tes4(0, {}), groups}), &err) && lo.build(&err);
}

// `convert` turns the built plugin into the thread's decoded data, which the predicates read.
template <typename Convert> static void run(const char *suite, Bytes (*build)(), const std::vector<Case> &cases, Convert convert) {
    auto once = [&](u32 r, u32 s) {
        t_drop_rec = r;
        t_drop_sub = s;
        esm::LoadOrder lo;
        const bool ok = load(lo, build()) && convert(lo);
        t_drop_rec = t_drop_sub = 0;
        return ok;
    };
    int checks = 0, fails = 0;
    std::string log;
    auto check = [&](bool ok, const Case &c, const char *why) {
        checks++;
        if (ok) return;
        fails++;
        log += std::string("FAIL ") + __FILE__ + ":" + std::to_string(c.line) + " [" + suite + "] " + c.rec + "." +
               esm::tag_str(c.sub_tag) + " " + why + ": " + c.text + "\n";
    };
    std::map<std::pair<u32, u32>, std::vector<const Case *>> by_pair;
    const bool full = once(0, 0);
    for (const Case &c : cases) {
        check(full && c.ok(), c, "is not decoded");
        by_pair[{c.rec_tag, c.sub_tag}].push_back(&c);
    }
    for (const auto &kv : by_pair) {
        const bool ok = once(kv.first.first, kv.first.second);
        for (const Case *c : kv.second) check(ok && !c->ok(), *c, "cannot fail (holds without the subrecord)");
    }
    std::lock_guard<std::mutex> lock(g_mutex);
    g_checks += checks;
    g_fail += fails;
    std::fputs(log.c_str(), stdout);
    for (const auto &kv : by_pair) g_pairs.insert(kv.first);
    g_built.insert(t_built.begin(), t_built.end());
}

// ---------------- record tables ('OSKR') ----------------
static thread_local std::vector<world::Payload> t_tables;

static const u8 *table(const char (&t)[5]) {
    const u64 key = rec::table_key(tag(t));
    for (const auto &p : t_tables) if (p.key == key) return p.bytes.data();
    return nullptr;
}
template <typename Row> static const Row &row(const char (&t)[5], u32 key) {  // all zero when there is no such row
    static const Row zero{};
    const u8 *p = table(t);
    const Row *r = p ? (const Row *)osk_rec_find(p, key) : nullptr;
    return r ? *r : zero;
}
static bool has(const char (&t)[5], u32 key) { const u8 *p = table(t); return p && osk_rec_find(p, key); }
template <typename E> static E item(const char (&t)[5], OskRecList l, u32 i) {  // zero past the end of the list
    E e{};
    const u8 *p = table(t);
    if (p && i < l.count) std::memcpy(&e, osk_rec_list(p, l, sizeof(E) / 4) + i * (sizeof(E) / 4), sizeof e);
    return e;
}
static u32 form(const char (&t)[5], OskRecList l, u32 i = 0) { return item<u32>(t, l, i); }
using Pair = std::array<u32, 2>;    // {form, count / rank} lists
using Triple = std::array<u32, 3>;
static Pair pair(const char (&t)[5], OskRecList l, u32 i = 0) { return item<Pair>(t, l, i); }
static Triple triple(const char (&t)[5], OskRecList l, u32 i = 0) { return item<Triple>(t, l, i); }
static std::string pool(const char (&t)[5], u32 off) {
    const u8 *p = table(t);
    return p ? std::string((const char *)p + ((const OskRecTableHeader *)p)->rows_offset + off) : std::string();
}
static std::vector<u32> info_order(u32 topic) {
    const OskRecList l = row<OskRecDial>("DIAL", topic).infos;
    std::vector<u32> out;
    for (u32 i = 0; i < l.count; i++) out.push_back(form("DIAL", l, i));
    return out;
}
static std::string strp(u32 off) { return pool("STRP", off); }
static std::string strl(u32 off) { return pool("STRL", off); }
static std::string strd(u32 off) { return pool("STRD", off); }
static std::string strx(u32 off) { return pool("STRX", off); }
static std::string edid(u32 form_id) { return pool("EDST", row<u32>("EDID", form_id)); }
static OskRecCond cond(OskRecCondRef c, u32 i = 0) {
    OskRecCond o{};
    const u8 *p = table("CNDP");
    if (p && i < c.count) std::memcpy(&o, p + ((const OskRecTableHeader *)p)->rows_offset + (c.first + i) * sizeof o, sizeof o);
    return o;
}
// 'FSUB' / 'RSUB': value `i` of a subrecord (0 when it is not stored).
static u32 fs(u32 form_id, const char (&sub)[5], u32 i = 0, u32 scope = OSK_FSUB_NO_SCOPE) {
    const u32 *v = osk_rec_fsub(table("FSUB"), form_id, tag(sub), scope, i);
    return v ? *v : 0;
}
static u32 rs(u32 form_id, const char (&sub)[5], u32 i = 0) {
    const u32 *v = osk_rec_fsub(table("RSUB"), form_id, tag(sub), OSK_FSUB_NO_SCOPE, i);
    return v ? *v : 0;
}
static f32 as_f(u32 v) { f32 f; std::memcpy(&f, &v, 4); return f; }
static f32 fsf(u32 form_id, const char (&sub)[5], u32 i = 0) { return as_f(fs(form_id, sub, i)); }
static f32 rsf(u32 form_id, const char (&sub)[5], u32 i = 0) { return as_f(rs(form_id, sub, i)); }
static std::string fss(u32 form_id, const char (&sub)[5]) { return strx(fs(form_id, sub)); }

static bool convert_tables(const esm::LoadOrder &lo) {
    rec::Result res;
    std::string err;
    if (!rec::convert_records(lo, nullptr, rec::Options(), res, &err)) return false;
    t_tables = std::move(res.payloads);
    return true;
}

// The placed fixture also gives what destroyed things turn into (doors.osk 'DMDL', from destruction_models).
static thread_local std::vector<rec::DestModel> t_dmdl;
static bool convert_placed(const esm::LoadOrder &lo) {
    t_dmdl = rec::destruction_models(lo);
    return convert_tables(lo);
}
static const rec::DestModel *dmdl(u32 base, u32 stage) {
    for (const rec::DestModel &m : t_dmdl) if (m.base == base && m.stage == stage) return &m;
    return nullptr;
}
static size_t dmdl_count(u32 base) {
    size_t n = 0;
    for (const rec::DestModel &m : t_dmdl) n += m.base == base;
    return n;
}

struct Effect { u32 mgef; f32 magnitude; u32 area, duration; };  // ALCH / INGR / SCRL / SPEL / ENCH effect lists

// ---- items ----
static Bytes items_plugin() {
    Bytes ench_alch = pack(45, 0x10000u, 0x801u, 0.25f, 0x802u);
    Bytes weap_dnam(100, 0);
    auto at = [](Bytes &b, size_t o, auto v) { std::memcpy(&b[o], &v, sizeof v); };
    at(weap_dnam, 0, b8(6)); at(weap_dnam, 4, 1.1f); at(weap_dnam, 8, 0.9f); at(weap_dnam, 12, h16(0x80)); at(weap_dnam, 28, 500.f);
    at(weap_dnam, 32, 2000.f); at(weap_dnam, 76, 8); at(weap_dnam, 96, 0.75f);
    return cat({
        grp("KYWD", 0x10, {S("EDID", "KwTest"), S("CNAM", pack(0x00FF8040u))}),
        grp("WEAP", 0x20, {S("EDID", "WeapTest"), S("FULL", "Test Blade"), S("MODL", "Weapons\\Blade.nif"), S("KWDA", pack(0x10u, 0x11u)),
                           S("DATA", pack(350, 9.5f, h16(14))), S("DNAM", weap_dnam), S("CRDT", pack(h16(7), h16(0), 1.5f, 0u, 0u)),
                           S("EITM", pack(0x811u)), S("CNAM", pack(0x812u)), S("ETYP", pack(0x813u)), S("BIDS", pack(0x814u)),
                           S("DESC", "Glows"), S("EAMT", pack(h16(900))), S("NNAM", "SideNode"), S("UNAM", pack(0x815u)),
                           S("VNAM", pack(2u))}),
        grp("ARMO", 0x21, {S("EDID", "ArmoTest"), S("FULL", "Test Cuirass"), S("MOD2", "Armor\\M.nif"), S("MOD4", "Armor\\F.nif"),
                           S("KWDA", pack(0x10u)), S("DATA", pack(125, 35.f)), S("DNAM", pack(3250)), S("BOD2", pack(0x4u, 2u)),
                           S("RNAM", pack(0x19u)), S("EITM", pack(0x821u)), S("TNAM", pack(0x822u)), S("MODL", pack(0x823u)),
                           S("DESC", "Heavy plate"), S("ETYP", pack(0x824u))}),
        grp("ARMO", 0x22, {S("EDID", "ArmoOld"), S("BODT", pack(0x8u, 0u, 1u))}),
        grp("AMMO", 0x23, {S("EDID", "AmmoTest"), S("FULL", "Test Arrow"), S("MODL", "Weapons\\Arrow.nif"), S("KWDA", pack(0x10u)),
                           S("DATA", pack(0x831u, 4u, 12.f, 3)), S("DESC", "Pointy")}),
        grp("MISC", 0x24, {S("EDID", "MiscTest"), S("FULL", "Test Ingot"), S("MODL", "Clutter\\Ingot.nif"), S("KWDA", pack(0x10u)),
                           S("DATA", pack(20, 1.f)), S("ICON", "Clutter\\Ingot.dds")}),
        grp("MISC", 0x7E1, {S("EDID", "MiscHidden"), S("FULL", "Test House Part")}, 0x4),  // not for the player (a part of a Hearthfire house)
        grp("KEYM", 0x25, {S("EDID", "KeymTest"), S("FULL", "Test Key"), S("MODL", "Clutter\\Key.nif"), S("KWDA", pack(0x10u)),
                           S("DATA", pack(2, 0.5f))}),
        grp("BOOK", 0x26, {S("EDID", "BookTest"), S("FULL", "Test Tome"), S("MODL", "Clutter\\Book.nif"), S("KWDA", pack(0x10u)),
                           S("DATA", pack(b8(4), b8(1), h16(0), 0x841u, 50, 1.25f)), S("DESC", "Once upon a time"), S("CNAM", "A spell tome")}),
        grp("ALCH", 0x27, {S("EDID", "AlchTest"), S("FULL", "Test Potion"), S("MODL", "Clutter\\Potion.nif"), S("KWDA", pack(0x10u)),
                           S("DATA", pack(0.5f)), S("ENIT", ench_alch), S("EFID", pack(0x851u)), S("EFIT", efit(25.f, 2, 60))}),
        grp("INGR", 0x28, {S("EDID", "IngrTest"), S("FULL", "Test Root"), S("MODL", "Plants\\Root.nif"), S("KWDA", pack(0x10u)),
                           S("DATA", pack(5, 0.1f)), S("ENIT", pack(6, 2u)), S("EFID", pack(0x861u)), S("EFIT", efit(3.f, 1, 10))}),
        grp("SLGM", 0x29, {S("EDID", "SlgmTest"), S("FULL", "Test Gem"), S("MODL", "Clutter\\Gem.nif"), S("KWDA", pack(0x10u)),
                           S("DATA", pack(500, 1.f)), S("SOUL", pack(b8(3))), S("SLCP", pack(b8(5))), S("NAM0", pack(0x871u))}),
        grp("SCRL", 0x2A, {S("EDID", "ScrlTest"), S("FULL", "Test Scroll"), S("MODL", "Clutter\\Scroll.nif"), S("KWDA", pack(0x10u)),
                           S("DATA", pack(87, 0.5f)), S("SPIT", pack(120u, 1u, 0u, 0.5f, 1u, 2u, 3.f, 4096.f, 0x881u)),
                           S("ETYP", pack(0x882u)), S("MDOB", pack(0x883u)), S("DESC", "Boom"), S("EFID", pack(0x884u)),
                           S("EFIT", efit(40.f, 15, 2)), S("CTDA", ctda(1.f))}),
        grp("CONT", 0x2B, {S("EDID", "ContTest"), S("FULL", "Test Chest"), S("MODL", "Clutter\\Chest.nif"),
                           S("DATA", pack(b8(2), 10.f)), S("CNTO", pack(0x24u, 4)), S("COED", pack(0x891u, 2u, 0.5f)),
                           S("SNAM", pack(0x892u)), S("QNAM", pack(0x893u)), S("MODS", alt_tex("Lid", 0x894, 3))}),
        grp("OTFT", 0x2C, {S("EDID", "OtftTest"), S("INAM", pack(0x21u, 0x22u))}),
        grp("LVLI", 0x2D, {S("EDID", "LvliTest"), S("LVLD", pack(b8(25))), S("LVLF", pack(b8(3))), S("LVLG", pack(0x8A1u)),
                           S("LVLO", pack(h16(5), h16(0), 0x24u, h16(2), h16(0)))}),
        grp("LVLN", 0x2E, {S("EDID", "LvlnTest"), S("LVLD", pack(b8(15))), S("LVLF", pack(b8(1))), S("LVLG", pack(0x8A2u)),
                           S("LVLO", pack(h16(8), h16(0), 0x8A3u, h16(1), h16(0)))}),
        grp("LVSP", 0x2F, {S("EDID", "LvspTest"), S("LVLD", pack(b8(30))), S("LVLF", pack(b8(4))), S("LVLG", pack(0x8A4u)),
                           S("LVLO", pack(h16(10), h16(0), 0x8A5u, h16(1), h16(0)))}),
        grp("ARMA", 0x30, {S("MOD4", "Armor\\1stM.nif"), S("MOD5", "Armor\\1stF.nif"), S("NAM2", pack(0x8B1u)), S("NAM3", pack(0x8B2u))}),
        grp("APPA", 0x31, {S("FULL", "Test Mortar"), S("DESC", "Grinds"), S("QUAL", pack(3u)), S("DATA", pack(60, 2.5f))}),
    });
}
#define ITEM(type, id, Row, base, edid_, full_, mesh_, value_, weight_)                             \
    T(type, "EDID", edid(id) == edid_),                                                            \
    T(type, "FULL", strp(row<Row>(type, id) base.name) == full_),                                  \
    T(type, "KWDA", form(type, row<Row>(type, id) base.keywords) == 0x10),                         \
    T(type, "MODL", strp(row<Row>(type, id) base.model) == mesh_ && row<Row>(type, id) base.model_key == osk_path_key(mesh_)), \
    T(type, "DATA", row<Row>(type, id) base.value == value_ && row<Row>(type, id) base.weight == weight_)
static const std::vector<Case> kItems = {
    T("KYWD", "EDID", strp(row<OskRecKywd>("KYWD", 0x10).edid) == "KwTest"),
    T("KYWD", "CNAM", fs(0x10, "CNAM") == 0x00FF8040),
    ITEM("WEAP", 0x20, OskRecWeap, .item, "WeapTest", "Test Blade", "meshes/weapons/blade.nif", 350, 9.5f),
    T("WEAP", "DATA", row<OskRecWeap>("WEAP", 0x20).damage == 14),
    T("WEAP", "DNAM", row<OskRecWeap>("WEAP", 0x20).anim_type == 6 && row<OskRecWeap>("WEAP", 0x20).speed == 1.1f &&
                      row<OskRecWeap>("WEAP", 0x20).reach == 0.9f && row<OskRecWeap>("WEAP", 0x20).flags == 0x80 &&
                      row<OskRecWeap>("WEAP", 0x20).range_min == 500.f && row<OskRecWeap>("WEAP", 0x20).range_max == 2000.f &&
                      row<OskRecWeap>("WEAP", 0x20).skill == 8 && row<OskRecWeap>("WEAP", 0x20).stagger == 0.75f),
    T("WEAP", "CRDT", row<OskRecWeap>("WEAP", 0x20).crit_damage == 7 && row<OskRecWeap>("WEAP", 0x20).crit_mult == 1.5f),
    T("WEAP", "EITM", row<OskRecWeap>("WEAP", 0x20).enchantment == 0x811),
    T("WEAP", "CNAM", row<OskRecWeap>("WEAP", 0x20).template_form == 0x812),
    T("WEAP", "ETYP", row<OskRecWeap>("WEAP", 0x20).equip_type == 0x813),
    T("WEAP", "BIDS", fs(0x20, "BIDS") == 0x814),
    T("WEAP", "DESC", fss(0x20, "DESC") == "Glows"),
    T("WEAP", "EAMT", fs(0x20, "EAMT") == 900),
    T("WEAP", "NNAM", fss(0x20, "NNAM") == "SideNode"),
    T("WEAP", "UNAM", fs(0x20, "UNAM") == 0x815),
    T("WEAP", "VNAM", fs(0x20, "VNAM") == 2),
    T("ARMO", "EDID", edid(0x21) == "ArmoTest"),
    T("ARMO", "FULL", strp(row<OskRecArmo>("ARMO", 0x21).item.name) == "Test Cuirass"),
    T("ARMO", "KWDA", form("ARMO", row<OskRecArmo>("ARMO", 0x21).item.keywords) == 0x10),
    T("ARMO", "MOD2", strp(row<OskRecArmo>("ARMO", 0x21).item.model) == "meshes/armor/m.nif"),
    T("ARMO", "MOD4", strp(row<OskRecArmo>("ARMO", 0x21).female_model) == "meshes/armor/f.nif"),
    T("ARMO", "DATA", row<OskRecArmo>("ARMO", 0x21).item.value == 125 && row<OskRecArmo>("ARMO", 0x21).item.weight == 35.f),
    T("ARMO", "DNAM", row<OskRecArmo>("ARMO", 0x21).armor_rating == 32.5f),
    T("ARMO", "BOD2", row<OskRecArmo>("ARMO", 0x21).biped_flags == 4 && row<OskRecArmo>("ARMO", 0x21).armor_type == 2),
    T("ARMO", "BODT", row<OskRecArmo>("ARMO", 0x22).biped_flags == 8 && row<OskRecArmo>("ARMO", 0x22).armor_type == 1),
    T("ARMO", "RNAM", row<OskRecArmo>("ARMO", 0x21).race == 0x19),
    T("ARMO", "EITM", row<OskRecArmo>("ARMO", 0x21).enchantment == 0x821),
    T("ARMO", "TNAM", row<OskRecArmo>("ARMO", 0x21).template_form == 0x822),
    T("ARMO", "MODL", form("ARMO", row<OskRecArmo>("ARMO", 0x21).addons) == 0x823),
    T("ARMO", "DESC", fss(0x21, "DESC") == "Heavy plate"),
    T("ARMO", "ETYP", fs(0x21, "ETYP") == 0x824),
    T("AMMO", "EDID", edid(0x23) == "AmmoTest"),
    T("AMMO", "FULL", strp(row<OskRecAmmo>("AMMO", 0x23).item.name) == "Test Arrow"),
    T("AMMO", "MODL", strp(row<OskRecAmmo>("AMMO", 0x23).item.model) == "meshes/weapons/arrow.nif"),
    T("AMMO", "KWDA", form("AMMO", row<OskRecAmmo>("AMMO", 0x23).item.keywords) == 0x10),
    T("AMMO", "DATA", row<OskRecAmmo>("AMMO", 0x23).projectile == 0x831 && row<OskRecAmmo>("AMMO", 0x23).flags == 4 &&
                      row<OskRecAmmo>("AMMO", 0x23).damage == 12.f && row<OskRecAmmo>("AMMO", 0x23).item.value == 3),
    T("AMMO", "DESC", fss(0x23, "DESC") == "Pointy"),
    ITEM("MISC", 0x24, OskRecItem, , "MiscTest", "Test Ingot", "meshes/clutter/ingot.nif", 20, 1.f),
    T("MISC", "ICON", fss(0x24, "ICON") == "textures/clutter/ingot.dds"),
    // the record's own flag 0x4 comes along with the name the workbench shows
    T("MISC", "FULL", strp(row<OskRecMisc>("MISC", 0x7E1).item.name) == "Test House Part" &&
                          row<OskRecMisc>("MISC", 0x7E1).flags == OSK_RMISC_NOT_PLAYABLE && !row<OskRecMisc>("MISC", 0x24).flags),
    ITEM("KEYM", 0x25, OskRecItem, , "KeymTest", "Test Key", "meshes/clutter/key.nif", 2, 0.5f),
    ITEM("BOOK", 0x26, OskRecBook, .item, "BookTest", "Test Tome", "meshes/clutter/book.nif", 50, 1.25f),
    T("BOOK", "DATA", row<OskRecBook>("BOOK", 0x26).flags == 4 && row<OskRecBook>("BOOK", 0x26).type == 1 &&
                      row<OskRecBook>("BOOK", 0x26).teaches == 0x841),
    T("BOOK", "DESC", strl(row<OskRecBook>("BOOK", 0x26).text) == "Once upon a time"),
    T("BOOK", "CNAM", fss(0x26, "CNAM") == "A spell tome"),
    T("ALCH", "EDID", edid(0x27) == "AlchTest"),
    T("ALCH", "FULL", strp(row<OskRecAlch>("ALCH", 0x27).item.name) == "Test Potion"),
    T("ALCH", "MODL", strp(row<OskRecAlch>("ALCH", 0x27).item.model) == "meshes/clutter/potion.nif"),
    T("ALCH", "KWDA", form("ALCH", row<OskRecAlch>("ALCH", 0x27).item.keywords) == 0x10),
    T("ALCH", "DATA", row<OskRecAlch>("ALCH", 0x27).item.weight == 0.5f),
    T("ALCH", "ENIT", row<OskRecAlch>("ALCH", 0x27).item.value == 45 && row<OskRecAlch>("ALCH", 0x27).flags == 0x10000 &&
                      row<OskRecAlch>("ALCH", 0x27).addiction == 0x801 && row<OskRecAlch>("ALCH", 0x27).addiction_chance == 0.25f &&
                      row<OskRecAlch>("ALCH", 0x27).sound_consume == 0x802),
    T("ALCH", "EFID", item<Effect>("ALCH", row<OskRecAlch>("ALCH", 0x27).effects, 0).mgef == 0x851),
    T("ALCH", "EFIT", item<Effect>("ALCH", row<OskRecAlch>("ALCH", 0x27).effects, 0).magnitude == 25.f &&
                      item<Effect>("ALCH", row<OskRecAlch>("ALCH", 0x27).effects, 0).duration == 60),
    ITEM("INGR", 0x28, OskRecIngr, .item, "IngrTest", "Test Root", "meshes/plants/root.nif", 5, 0.1f),
    T("INGR", "ENIT", row<OskRecIngr>("INGR", 0x28).ingredient_value == 6 && row<OskRecIngr>("INGR", 0x28).flags == 2),
    T("INGR", "EFID", item<Effect>("INGR", row<OskRecIngr>("INGR", 0x28).effects, 0).mgef == 0x861),
    T("INGR", "EFIT", item<Effect>("INGR", row<OskRecIngr>("INGR", 0x28).effects, 0).duration == 10),
    ITEM("SLGM", 0x29, OskRecSlgm, .item, "SlgmTest", "Test Gem", "meshes/clutter/gem.nif", 500, 1.f),
    T("SLGM", "SOUL", row<OskRecSlgm>("SLGM", 0x29).soul == 3),
    T("SLGM", "SLCP", row<OskRecSlgm>("SLGM", 0x29).capacity == 5),
    T("SLGM", "NAM0", row<OskRecSlgm>("SLGM", 0x29).linked_filled == 0x871),
    ITEM("SCRL", 0x2A, OskRecScrl, .item, "ScrlTest", "Test Scroll", "meshes/clutter/scroll.nif", 87, 0.5f),
    T("SCRL", "SPIT", row<OskRecScrl>("SCRL", 0x2A).base_cost == 120 && row<OskRecScrl>("SCRL", 0x2A).flags == 1 &&
                      row<OskRecScrl>("SCRL", 0x2A).charge_time == 0.5f && row<OskRecScrl>("SCRL", 0x2A).cast_type == 1 &&
                      row<OskRecScrl>("SCRL", 0x2A).delivery == 2 && row<OskRecScrl>("SCRL", 0x2A).cast_duration == 3.f &&
                      row<OskRecScrl>("SCRL", 0x2A).range == 4096.f && row<OskRecScrl>("SCRL", 0x2A).half_cost_perk == 0x881),
    T("SCRL", "ETYP", row<OskRecScrl>("SCRL", 0x2A).equip_type == 0x882),
    T("SCRL", "MDOB", row<OskRecScrl>("SCRL", 0x2A).menu_object == 0x883),
    T("SCRL", "DESC", strp(row<OskRecScrl>("SCRL", 0x2A).desc) == "Boom"),
    T("SCRL", "EFID", item<Effect>("SCRL", row<OskRecScrl>("SCRL", 0x2A).effects, 0).mgef == 0x884),
    T("SCRL", "EFIT", item<Effect>("SCRL", row<OskRecScrl>("SCRL", 0x2A).effects, 0).area == 15),
    T("SCRL", "CTDA", row<OskRecScrl>("SCRL", 0x2A).cond_mask == 1),
    T("CONT", "EDID", edid(0x2B) == "ContTest"),
    T("CONT", "FULL", strp(row<OskRecCont>("CONT", 0x2B).name) == "Test Chest"),
    T("CONT", "MODL", strp(row<OskRecCont>("CONT", 0x2B).model) == "meshes/clutter/chest.nif"),
    T("CONT", "DATA", row<OskRecCont>("CONT", 0x2B).flags == 2 && row<OskRecCont>("CONT", 0x2B).weight == 10.f),
    T("CONT", "CNTO", pair("CONT", row<OskRecCont>("CONT", 0x2B).items) == Pair{0x24, 4}),
    T("CONT", "COED", item<OskRecCoedEntry>("COED", row<OskRecCoed>("COED", 0x2B).entries, 0).owner == 0x891 &&
                      item<OskRecCoedEntry>("COED", row<OskRecCoed>("COED", 0x2B).entries, 0).global_or_rank == 2 &&
                      item<OskRecCoedEntry>("COED", row<OskRecCoed>("COED", 0x2B).entries, 0).condition == 0.5f),
    T("CONT", "SNAM", fs(0x2B, "SNAM") == 0x892),
    T("CONT", "QNAM", fs(0x2B, "QNAM") == 0x893),
    T("CONT", "MODS", item<OskRecAltTex>("ALTX", row<OskRecAltx>("ALTX", 0x2B).entries, 0).texture_set == 0x894 &&
                      item<OskRecAltTex>("ALTX", row<OskRecAltx>("ALTX", 0x2B).entries, 0).index == 3 &&
                      strx(item<OskRecAltTex>("ALTX", row<OskRecAltx>("ALTX", 0x2B).entries, 0).node) == "Lid"),
    T("OTFT", "EDID", edid(0x2C) == "OtftTest"),
    T("OTFT", "INAM", form("OTFT", row<OskRecOtft>("OTFT", 0x2C).items, 1) == 0x22),
    T("LVLI", "EDID", edid(0x2D) == "LvliTest"),
    T("LVLI", "LVLD", row<OskRecLvl>("LVLI", 0x2D).chance_none == 25),
    T("LVLI", "LVLF", row<OskRecLvl>("LVLI", 0x2D).flags == 3),
    T("LVLI", "LVLG", row<OskRecLvl>("LVLI", 0x2D).global == 0x8A1),
    T("LVLI", "LVLO", triple("LVLI", row<OskRecLvl>("LVLI", 0x2D).entries) == Triple{5, 0x24, 2}),
    T("LVLN", "EDID", edid(0x2E) == "LvlnTest"),
    T("LVLN", "LVLD", row<OskRecLvl>("LVLN", 0x2E).chance_none == 15),
    T("LVLN", "LVLF", row<OskRecLvl>("LVLN", 0x2E).flags == 1),
    T("LVLN", "LVLG", row<OskRecLvl>("LVLN", 0x2E).global == 0x8A2),
    T("LVLN", "LVLO", triple("LVLN", row<OskRecLvl>("LVLN", 0x2E).entries) == Triple{8, 0x8A3, 1}),
    T("LVSP", "EDID", edid(0x2F) == "LvspTest"),
    T("LVSP", "LVLD", row<OskRecLvl>("LVSP", 0x2F).chance_none == 30),
    T("LVSP", "LVLF", row<OskRecLvl>("LVSP", 0x2F).flags == 4),
    T("LVSP", "LVLG", row<OskRecLvl>("LVSP", 0x2F).global == 0x8A4),
    T("LVSP", "LVLO", triple("LVSP", row<OskRecLvl>("LVSP", 0x2F).entries) == Triple{10, 0x8A5, 1}),
    T("ARMA", "MOD4", fss(0x30, "MOD4") == "meshes/armor/1stm.nif"),
    T("ARMA", "MOD5", fss(0x30, "MOD5") == "meshes/armor/1stf.nif"),
    T("ARMA", "NAM2", fs(0x30, "NAM2") == 0x8B1),
    T("ARMA", "NAM3", fs(0x30, "NAM3") == 0x8B2),
    T("APPA", "FULL", fss(0x31, "FULL") == "Test Mortar"),
    T("APPA", "DESC", fss(0x31, "DESC") == "Grinds"),
    T("APPA", "QUAL", fs(0x31, "QUAL") == 3),
    T("APPA", "DATA", fs(0x31, "DATA", 0) == 60 && fsf(0x31, "DATA", 1) == 2.5f),
};

// ---- actors, factions, perks, effects art ----
static Bytes body_part_data() {
    Bytes b = pack(1.5f, b8(0x11), b8(1), b8(40), b8(24), b8(30), b8(20), h16(3), 0xA01u, 0xA02u, 60.f, 0.5f, 4, 0xA03u, 0xA04u, 0.7f, 1.f);
    return cat({b, pack(2.f, 3.f, 4.f, 5.f, 6.f, 0xA05u, 0xA06u, b8(2), b8(1), h16(0), 1.25f)});
}
static Bytes race_data() {
    Bytes b(128, 0);
    const f32 f[] = {1.03f, 0.97f, 1.1f, 0.9f};
    b[0] = 18; b[1] = 10;
    std::memcpy(&b[16], f, sizeof f);
    const u32 flags = 1;
    std::memcpy(&b[32], &flags, 4);
    const f32 g[] = {50.f, 60.f, 70.f, 300.f, 1.f, 2.f, 3.f};
    std::memcpy(&b[36], g, sizeof g);
    return b;
}
static Bytes actors_plugin() {
    return cat({
        grp("GMST", 0x10, {S("EDID", "fTestSetting"), S("DATA", pack(2.5f))}),
        grp("GMST", 0x11, {S("EDID", "sTestText"), S("DATA", "Hello")}),
        grp("MOVT", 0x12, {S("EDID", "MovtTest"), S("MNAM", "TestWalk"), S("SPED", floats({1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11})),
                           S("INAM", floats({0.1f, 0.2f, 0.3f}))}),
        grp("RACE", 0x13, {S("EDID", "RaceTest"), S("FULL", "Test Folk"), S("SPLO", pack(0x901u)), S("WNAM", pack(0x902u)),
                           S("BOD2", pack(0x10u, 2u)), S("BODT", pack(0x20u, 0u, 1u)), S("KWDA", pack(0x903u)), S("DATA", race_data()),
                           S("MNAM"), S("ANAM", "Actors\\M\\skeleton.nif"), S("FNAM"), S("ANAM", "Actors\\F\\skeleton.nif"),
                           S("MTNM", "RUN1"), S("VTCK", pack(0x904u, 0x905u)), S("DNAM", pack(0x906u, 0x907u)), S("HCLF", pack(0x908u, 0x909u)),
                           S("TINL", pack(h16(120))), S("PNAM", pack(5.f)), S("UNAM", pack(3.f)), S("ATKD", pack(1.25f, 0.5f, 0x90Au, 4u, 10.f, 35.f, 0.6f, 0x90Bu, 0.1f, 0.2f, 1.5f)),
                           S("ATKE", "attackPowerStart"), S("GNAM", pack(0x90Cu)), S("NAM7", pack(0x90Du)), S("ONAM", pack(0x90Eu)), S("LNAM", pack(0x90Fu)),
                           S("NAME", "BODY"), S("MTYP", pack(0x910u)), S("SPED", floats({1.f, 2.f})), S("VNAM", pack(0x1FFu)), S("QNAM", pack(0x911u)),
                           S("UNES", pack(0x912u)), S("PHTN", "Aah"), S("PHWT", floats({0.25f, 0.5f})),
                           S("WKMV", pack(0x921u)), S("RNMV", pack(0x922u)), S("SWMV", pack(0x923u)), S("FLMV", pack(0x924u)), S("SNMV", pack(0x925u)),
                           S("SPMV", pack(0x926u)), S("NAM8", pack(0x913u)), S("RNAM", pack(0x914u)),
                           S("DFTM", pack(0x915u)), S("DFTF", pack(0x916u))}),
        grp("NPC_", 0x14, {S("EDID", "NpcTest"), S("FULL", "Test Guard"), S("SHRT", "Guard"), S("ACBS", pack(0x30u, h16(5), h16(6), h16(12), h16(2), h16(40), h16(110), h16(35), h16(0x2), h16(7), h16(9))),
                           S("SNAM", pack(0xB01u, b8(2))), S("INAM", pack(0xB02u)), S("VTCK", pack(0xB03u)), S("TPLT", pack(0xB04u)), S("RNAM", pack(0x13u)),
                           S("SPLO", pack(0xB05u)), S("WNAM", pack(0xB06u)), S("ANAM", pack(0xB07u)), S("ATKR", pack(0xB08u)), S("SPOR", pack(0xB09u)),
                           S("ECOR", pack(0xB0Au)), S("PRKR", pack(0xB0Bu, b8(3), b8(0), h16(0))), S("CNTO", pack(0xB0Cu, 6)), S("COED", pack(0xB0Du, 1u, 0.75f)),
                           S("AIDT", pack(b8(1), b8(2), b8(50), b8(1), b8(0), b8(2), b8(0), b8(1))), S("PKID", pack(0xB0Eu)), S("KWDA", pack(0xB0Fu)), S("CNAM", pack(0xB10u)),
                           S("DNAM", cat({Bytes(18, 21), Bytes(18, 3), pack(h16(111), h16(122), h16(133), h16(0))})), S("PNAM", pack(0xB11u)), S("HCLF", pack(0xB12u)),
                           S("ZNAM", pack(0xB13u)), S("GNAM", pack(0xB14u)), S("NAM5", pack(h16(255))), S("NAM6", pack(1.02f)), S("NAM7", pack(45.f)), S("NAM8", pack(2u)),
                           S("CSDT", pack(13u)), S("CSDI", pack(0xB15u)), S("CSDC", pack(b8(80))), S("CSCR", pack(0xB16u)), S("DOFT", pack(0xB17u)), S("SOFT", pack(0xB18u)),
                           S("DPLT", pack(0xB19u)), S("CRIF", pack(0xB1Au)), S("FTST", pack(0xB1Bu)), S("ATKD", pack(0.8f, 0.4f, 0u, 2u, 0.f, 30.f, 0.f, 0u, 0.f, 0.f, 1.f)),
                           S("ATKE", "bashStart"), S("OBND", pack(h16(-22), h16(-15), h16(0), h16(22), h16(15), h16(128))),
                           S("DEST", pack(90, b8(1), b8(1), h16(0))), S("DSTD", pack(b8(50), b8(0), b8(1), b8(4), 12, 0xB1Cu, 0xB1Du, 5)), S("DMDL", "Actors\\Broken.nif")}),
        grp("FACT", 0x15, {S("EDID", "FactTest"), S("FULL", "Test Guild"), S("XNAM", pack(0xC01u, 5, 3u)), S("DATA", pack(0x4040u)), S("JAIL", pack(0xC02u)), S("WAIT", pack(0xC03u)),
                           S("STOL", pack(0xC04u)), S("PLCN", pack(0xC05u)), S("CRGR", pack(0xC06u)), S("JOUT", pack(0xC07u)),
                           S("CRVA", pack(b8(1), b8(1), h16(1000), h16(40), h16(5), h16(25), h16(0), 0.5f, h16(100), h16(900))), S("RNAM", pack(2u)), S("MNAM", "Brother"),
                           S("FNAM", "Sister"), S("VEND", pack(0xC08u)), S("VENC", pack(0xC09u)), S("VENV", pack(h16(8), h16(20), h16(512), h16(0), b8(1), b8(1), h16(0))),
                           S("PLVD", pack(0u, 0xC0Au, 300u)), S("CTDA", ctda(4.f))}),
        grp("CLAS", 0x16, {S("EDID", "ClasTest"), S("FULL", "Test Warrior"), S("DESC", "Fights"),
                           S("DATA", cat({pack(0u, b8(6), b8(75)), Bytes(18, 4), pack(0.2f, 9u, b8(3), b8(2), b8(1), b8(1))}))}),
        grp("AVIF", 0x17, {S("EDID", "AVOneHanded"), S("FULL", "One-handed"), S("ANAM", "1H"), S("AVSK", floats({6.3f, 0.5f, 2.f, 1.f}))}),
        grp("CSTY", 0x18, {S("EDID", "CstyTest"), S("CSGD", floats({0.75f, 0.25f, 1, 1.5f, 0.5f, 2, 0.1f, 0.1f, 0.2f, 0.33f})), S("CSMD", floats({1, 2, 3, 4, 5, 6, 7, 8})),
                           S("CSME", floats({0.4f, 0.6f})), S("CSCR", floats({0.2f, 0.3f, 0.4f, 5})), S("CSLR", floats({0.6f})), S("CSFL", floats({1, 2, 3, 4, 5, 6, 7, 8})), S("DATA", pack(2u))}),
        grp("ECZN", 0x19, {S("EDID", "EcznTest"), S("DATA", pack(0xC11u, 0xC12u, b8(2), b8(6), b8(1), b8(30)))}),
        grp("SPGD", 0x1A, {S("EDID", "SpgdTest"), S("DATA", cat({floats({-1000, 1, 2, 30, 4, 5, 6}), pack(1u, 2u, 1u, 4096u, 800.f)})), S("ICON", "Sky\\Rain.dds")}),
        grp("ASPC", 0x1B, {S("EDID", "AspcTest"), S("SNAM", pack(0xC21u)), S("RDAT", pack(0xC22u)), S("BNAM", pack(0xC23u))}),
        grp("REVB", 0x1C, {S("EDID", "RevbTest"), S("DATA", pack(h16(2000), h16(5000), b8(-10), b8(-20), b8(-3), b8(-6), b8(50), b8(7), b8(11), b8(100), b8(90), b8(0)))}),
        grp("EQUP", 0x1D, {S("EDID", "EqupTest"), S("PNAM", pack(0xC31u, 0xC32u)), S("DATA", pack(1u))}),
        grp("RELA", 0x1E, {S("EDID", "RelaTest"), S("DATA", pack(0x14u, 0xC41u, h16(3), b8(0), b8(0x80), 0xC42u))}),
        grp("ASTP", 0x1F, {S("EDID", "AstpTest"), S("MPRT", "Father"), S("FPRT", "Mother"), S("MCHT", "Son"), S("FCHT", "Daughter"), S("DATA", pack(1u))}),
        grp("LCRT", 0x20, {S("EDID", "LcrtTest"), S("CNAM", pack(0x00112233u))}),
        grp("AACT", 0x21, {S("EDID", "AactTest"), S("CNAM", pack(0x00445566u))}),
        grp("BPTD", 0x22, {S("EDID", "BptdTest"), S("MODL", "Actors\\Parts.nif"), S("BPTN", "Head"), S("BPNN", "NPC Head"), S("BPNT", "NPC Target"), S("BPNI", "NPC Spine"),
                           S("BPND", body_part_data()), S("NAM1", "Actors\\Limb.nif"), S("NAM4", "GoreBone")}),
        grp("DUAL", 0x23, {S("EDID", "DualTest"), S("DATA", pack(0xC51u, 0xC52u, 0xC53u, 0xC54u, 0xC55u, 3u))}),
        grp("EFSH", 0x24, {S("EDID", "EfshTest"), S("ICON", "Effects\\Fill.dds"), S("ICO2", "Effects\\Part.dds"), S("NAM7", "Effects\\Holes.dds"), S("NAM8", "Effects\\MPal.dds"),
                           S("NAM9", "Effects\\PPal.dds"), S("DATA", cat({pack(0u, 5u, 1u, 3u, 0x00102030u, 0.25f, 0.5f), Bytes(372, 0)}))}),
        grp("RFCT", 0x25, {S("EDID", "RfctTest"), S("DATA", pack(0xC61u, 0xC62u, 5u))}),
        grp("ANIO", 0x26, {S("EDID", "AnioTest"), S("MODL", "AnimObjects\\Broom.nif"), S("BNAM", "AnimObjectUnequip")}),
        grp("CAMS", 0x27, {S("EDID", "CamsTest"), S("MODL", "Cameras\\Shot.nif"), S("MNAM", pack(0xC71u)), S("DATA", pack(2u, 1u, 2u, 8u, 0.5f, 0.6f, 0.7f, 5.f, 1.f, 0.9f, 32.f))}),
        grp("CPTH", 0x28, {S("EDID", "CpthTest"), S("CTDA", ctda(5.f)), S("ANAM", pack(0xC81u, 0xC82u)), S("DATA", pack(b8(2))), S("SNAM", pack(0xC83u))}),
        grp("FSTP", 0x29, {S("EDID", "FstpTest"), S("DATA", pack(0xC91u)), S("ANAM", "FootLeft")}),
        grp("FSTS", 0x2A, {S("EDID", "FstsTest"), S("XCNT", pack(1u, 2u, 0u, 0u, 0u)), S("DATA", pack(0xCA1u, 0xCA2u, 0xCA3u))}),
        grp("EYES", 0x2B, {S("EDID", "EyesTest"), S("FULL", "Grey"), S("ICON", "Actors\\Eyes.dds"), S("DATA", pack(b8(3)))}),
        grp("DOBJ", 0x2C, {S("DNAM", pack(tag("GOLD"), 0xFu))}),
        grp("PERK", 0x2D, {S("CTDA", ctda(20.f)), S("DATA", pack(b8(1), b8(20), b8(1), b8(1), b8(0))), S("NNAM", pack(0xCB1u)),
                           S("PRKE", pack(b8(2), b8(1), b8(9))), S("DATA", pack(b8(4), b8(3), b8(2))), S("PRKC", pack(b8(1))), S("CTDA", ctda(21.f)), S("EPFT", pack(b8(1))),
                           S("EPF2", "Harvest"), S("EPF3", pack(h16(6))), S("EPFD", pack(1.25f)), S("PRKF"),
                           // behind the end marker, outside any entry: these are the perk's own again
                           S("EPFT", pack(b8(7))), S("EPFD", pack(9.f, 9.f)), S("CTDA", ctda(22.f))}),
        grp("HDPT", 0x2E, {S("MODL", "Actors\\Hair.nif"), S("DATA", pack(b8(3))), S("PNAM", pack(3u)), S("HNAM", pack(0xCC1u))}),
        grp("ARMA", 0x2F, {S("BOD2", pack(0x4u, 2u)), S("RNAM", pack(0xCD1u)), S("DNAM", pack(b8(5), b8(6), b8(2), b8(0), 0u, 0.f)), S("MOD2", "Armor\\M_1.nif"), S("MOD3", "Armor\\F_1.nif"),
                           S("MODL", pack(0xCD2u))}),
        grp("ARMA", 0x30, {S("BODT", pack(0x8u, 0u, 1u))}),
    });
}
#define RACE_ row<OskRecRace>("RACE", 0x13)
#define NPC_ row<OskRecNpc>("NPC_", 0x14)
#define FACT_ row<OskRecFact>("FACT", 0x15)
#define FACX_ row<OskRecFacx>("FACX", 0x15)
#define PERK_ row<OskRecPerkEntries>("PRKE", 0x2D)
#define PENT_ item<OskRecPerkEntry>("PRKE", PERK_.entries, 0)
#define PART_ item<OskRecBodyPart>("BPTD", row<OskRecBptd>("BPTD", 0x22).parts, 0)
#define STAGE_(id, i) item<OskRecDstrStage>("DSTR", row<OskRecDstr>("DSTR", id).stages, i)
static OskRecAttack attack(u32 id) { return item<OskRecAttack>("ATKD", row<OskRecAtkd>("ATKD", id).attacks, 0); }
static const std::vector<Case> kActors = {
    T("GMST", "EDID", row<OskRecGmst>("GMST", osk_rec_edid_hash("fTestSetting")).form_id == 0x10),
    T("GMST", "DATA", row<OskRecGmst>("GMST", osk_rec_edid_hash("fTestSetting")).v.f == 2.5f &&
                      strp(row<OskRecGmst>("GMST", osk_rec_edid_hash("sTestText")).v.s) == "Hello"),
    T("MOVT", "EDID", edid(0x12) == "MovtTest"),
    T("MOVT", "MNAM", strp(row<OskRecMovt>("MOVT", 0x12).name) == "TestWalk"),
    T("MOVT", "SPED", row<OskRecMovt>("MOVT", 0x12).speed[0] == 1.f && row<OskRecMovt>("MOVT", 0x12).speed[10] == 11.f),
    T("MOVT", "INAM", row<OskRecMovt>("MOVT", 0x12).anim_change[2] == 0.3f),
    T("RACE", "EDID", edid(0x13) == "RaceTest"),
    T("RACE", "FULL", strp(RACE_.name) == "Test Folk"),
    T("RACE", "SPLO", form("RACE", RACE_.spells) == 0x901),
    T("RACE", "WNAM", RACE_.skin == 0x902),
    T("RACE", "BOD2", fs(0x13, "BOD2", 0) == 0x10 && fs(0x13, "BOD2", 1) == 2),
    T("RACE", "BODT", fs(0x13, "BODT", 0) == 0x20 && fs(0x13, "BODT", 2) == 1),
    T("RACE", "KWDA", form("RACE", RACE_.keywords) == 0x903),
    T("RACE", "DATA", RACE_.skill_boosts[0] == 18 && RACE_.height[0] == 1.03f && RACE_.weight[1] == 0.9f && RACE_.flags == 1 && RACE_.start_health == 50.f &&
                      RACE_.carry_weight == 300.f && RACE_.decel == 3.f),
    T("RACE", "MNAM", strp(RACE_.skeleton[0]) == "meshes/actors/m/skeleton.nif"),
    T("RACE", "FNAM", strp(RACE_.skeleton[1]) == "meshes/actors/f/skeleton.nif"),
    T("RACE", "ANAM", RACE_.skeleton_key[0] == osk_path_key("meshes/actors/m/skeleton.nif")),
    T("RACE", "MTNM", fs(0x13, "MTNM") == tag("RUN1")),
    T("RACE", "VTCK", RACE_.voice[0] == 0x904 && RACE_.voice[1] == 0x905),
    T("RACE", "DNAM", fs(0x13, "DNAM", 0) == 0x906 && fs(0x13, "DNAM", 1) == 0x907),
    T("RACE", "HCLF", fs(0x13, "HCLF", 1) == 0x909),
    T("RACE", "TINL", fs(0x13, "TINL") == 120),
    T("RACE", "PNAM", fsf(0x13, "PNAM") == 5.f),
    T("RACE", "UNAM", fsf(0x13, "UNAM") == 3.f),
    T("RACE", "ATKD", attack(0x13).damage_mult == 1.25f && attack(0x13).chance == 0.5f && attack(0x13).spell == 0x90A && attack(0x13).flags == OSK_ATK_POWER &&
                      attack(0x13).attack_angle == 10.f && attack(0x13).strike_angle == 35.f && attack(0x13).stagger == 0.6f && attack(0x13).attack_type == 0x90B &&
                      attack(0x13).knockdown == 0.1f && attack(0x13).recovery_time == 0.2f && attack(0x13).stamina_mult == 1.5f),
    T("RACE", "ATKE", strp(attack(0x13).event) == "attackPowerStart"),
    T("RACE", "GNAM", fs(0x13, "GNAM") == 0x90C),
    T("RACE", "NAM7", fs(0x13, "NAM7") == 0x90D),
    T("RACE", "ONAM", fs(0x13, "ONAM") == 0x90E),
    T("RACE", "LNAM", fs(0x13, "LNAM") == 0x90F),
    T("RACE", "NAME", fss(0x13, "NAME") == "BODY"),
    T("RACE", "MTYP", fs(0x13, "MTYP") == 0x910),
    T("RACE", "SPED", fsf(0x13, "SPED", 1) == 2.f),
    T("RACE", "VNAM", fs(0x13, "VNAM") == 0x1FF),
    T("RACE", "QNAM", fs(0x13, "QNAM") == 0x911),
    T("RACE", "UNES", fs(0x13, "UNES") == 0x912),
    T("RACE", "PHTN", fss(0x13, "PHTN") == "Aah"),
    T("RACE", "PHWT", fsf(0x13, "PHWT", 1) == 0.5f),
    T("RACE", "WKMV", RACE_.movt[0] == 0x921),
    T("RACE", "RNMV", RACE_.movt[1] == 0x922),
    T("RACE", "SWMV", RACE_.movt[2] == 0x923),
    T("RACE", "FLMV", RACE_.movt[3] == 0x924),
    T("RACE", "SNMV", RACE_.movt[4] == 0x925),
    T("RACE", "SPMV", RACE_.movt[5] == 0x926),
    T("RACE", "NAM8", fs(0x13, "NAM8") == 0x913),
    T("RACE", "RNAM", RACE_.armor_race == 0x914),
    T("RACE", "DFTM", fs(0x13, "DFTM") == 0x915),
    T("RACE", "DFTF", fs(0x13, "DFTF") == 0x916),
    T("NPC_", "EDID", edid(0x14) == "NpcTest"),
    T("NPC_", "FULL", strp(NPC_.name) == "Test Guard"),
    T("NPC_", "SHRT", strp(NPC_.short_name) == "Guard"),
    T("NPC_", "ACBS", NPC_.acbs_flags == 0x30 && NPC_.magicka_offset == 5 && NPC_.stamina_offset == 6 && NPC_.level == 12 && NPC_.calc_min_level == 2 &&
                      NPC_.calc_max_level == 40 && NPC_.speed_mult == 110 && NPC_.disposition_base == 35 && NPC_.template_flags == 2 && NPC_.health_offset == 7 &&
                      NPC_.bleedout_override == 9),
    T("NPC_", "SNAM", pair("NPC_", NPC_.factions) == Pair{0xB01, 2}),
    T("NPC_", "INAM", NPC_.death_item == 0xB02),
    T("NPC_", "VTCK", NPC_.voice == 0xB03),
    T("NPC_", "TPLT", NPC_.template_form == 0xB04),
    T("NPC_", "RNAM", NPC_.race == 0x13),
    T("NPC_", "SPLO", form("NPC_", NPC_.spells) == 0xB05),
    T("NPC_", "WNAM", NPC_.skin == 0xB06),
    T("NPC_", "ANAM", fs(0x14, "ANAM") == 0xB07),
    T("NPC_", "ATKR", row<OskRecAtkd>("ATKD", 0x14).attack_race == 0xB08),
    T("NPC_", "ATKD", attack(0x14).damage_mult == 0.8f && attack(0x14).flags == OSK_ATK_BASH),
    T("NPC_", "ATKE", strp(attack(0x14).event) == "bashStart"),
    T("NPC_", "SPOR", fs(0x14, "SPOR") == 0xB09),
    T("NPC_", "ECOR", fs(0x14, "ECOR") == 0xB0A),
    T("NPC_", "PRKR", pair("NPC_", NPC_.perks) == Pair{0xB0B, 3}),
    T("NPC_", "CNTO", pair("NPC_", NPC_.inventory) == Pair{0xB0C, 6}),
    T("NPC_", "COED", item<OskRecCoedEntry>("COED", row<OskRecCoed>("COED", 0x14).entries, 0).owner == 0xB0D),
    T("NPC_", "AIDT", NPC_.ai[0] == 1 && NPC_.ai[2] == 50 && NPC_.ai[5] == 2),
    T("NPC_", "PKID", form("NPC_", NPC_.packages) == 0xB0E),
    T("NPC_", "KWDA", form("NPC_", NPC_.keywords) == 0xB0F),
    T("NPC_", "CNAM", NPC_.klass == 0xB10),
    T("NPC_", "DNAM", NPC_.skill_values[17] == 21 && NPC_.skill_offsets[0] == 3 && NPC_.health == 111 && NPC_.magicka == 122 && NPC_.stamina == 133),
    T("NPC_", "PNAM", form("NPC_", NPC_.head_parts) == 0xB11),
    T("NPC_", "HCLF", NPC_.hair_color == 0xB12),
    T("NPC_", "ZNAM", NPC_.combat_style == 0xB13),
    T("NPC_", "GNAM", fs(0x14, "GNAM") == 0xB14),
    T("NPC_", "NAM5", fs(0x14, "NAM5") == 255),
    T("NPC_", "NAM6", NPC_.height == 1.02f),
    T("NPC_", "NAM7", NPC_.weight == 45.f),
    T("NPC_", "NAM8", fs(0x14, "NAM8") == 2),
    T("NPC_", "CSDT", fs(0x14, "CSDT") == 13),
    T("NPC_", "CSDI", fs(0x14, "CSDI") == 0xB15),
    T("NPC_", "CSDC", fs(0x14, "CSDC") == 80),
    T("NPC_", "CSCR", fs(0x14, "CSCR") == 0xB16),
    T("NPC_", "DOFT", NPC_.outfit == 0xB17),
    T("NPC_", "SOFT", NPC_.sleep_outfit == 0xB18),
    T("NPC_", "DPLT", NPC_.default_package_list == 0xB19),
    T("NPC_", "CRIF", NPC_.crime_faction == 0xB1A),
    T("NPC_", "FTST", NPC_.face_texture_set == 0xB1B),
    T("NPC_", "OBND", row<OskRecObnd>("OBND", 0x14).min[0] == -22 && row<OskRecObnd>("OBND", 0x14).max[2] == 128),
    T("NPC_", "DEST", row<OskRecDstr>("DSTR", 0x14).health == 90 && row<OskRecDstr>("DSTR", 0x14).vats_targetable == 1),
    T("NPC_", "DSTD", STAGE_(0x14, 0).health_pct == 50 && STAGE_(0x14, 0).model_damage_stage == 1 && STAGE_(0x14, 0).flags == OSK_DSTS_DESTROY &&
                      STAGE_(0x14, 0).self_damage == 12 && STAGE_(0x14, 0).explosion == 0xB1C && STAGE_(0x14, 0).debris == 0xB1D && STAGE_(0x14, 0).debris_count == 5),
    T("NPC_", "DMDL", strx(STAGE_(0x14, 0).model) == "meshes/actors/broken.nif"),
    T("FACT", "EDID", edid(0x15) == "FactTest"),
    T("FACT", "FULL", strp(FACT_.name) == "Test Guild"),
    T("FACT", "XNAM", triple("FACT", FACT_.relations) == Triple{0xC01, 5, 3}),
    T("FACT", "DATA", FACT_.flags == 0x4040 && FACX_.flags == 0x4040),
    T("FACT", "JAIL", FACT_.jail_marker == 0xC02),
    T("FACT", "WAIT", FACX_.wait_marker == 0xC03),
    T("FACT", "STOL", FACT_.stolen_goods == 0xC04),
    T("FACT", "PLCN", FACX_.player_chest == 0xC05),
    T("FACT", "CRGR", FACX_.crime_group == 0xC06),
    T("FACT", "JOUT", FACX_.jail_outfit == 0xC07),
    T("FACT", "CRVA", FACT_.crime_arrest == 1 && FACT_.crime_murder == 1000 && FACT_.crime_assault == 40 && FACT_.crime_steal_mult == 0.5f && FACT_.crime_werewolf == 900),
    T("FACT", "RNAM", item<OskRecFacxRank>("FACX", FACX_.ranks, 0).rank == 2),
    T("FACT", "MNAM", strp(item<OskRecFacxRank>("FACX", FACX_.ranks, 0).male_title) == "Brother"),
    T("FACT", "FNAM", strp(item<OskRecFacxRank>("FACX", FACX_.ranks, 0).female_title) == "Sister"),
    T("FACT", "VEND", FACT_.vendor_list == 0xC08),
    T("FACT", "VENC", FACX_.merchant_chest == 0xC09),
    T("FACT", "VENV", FACX_.start_hour == 8 && FACX_.end_hour == 20 && FACX_.radius == 512 && FACX_.buys_stolen == 1 && FACX_.not_sell_buy == 1),
    T("FACT", "PLVD", FACX_.loc_form == 0xC0A && FACX_.loc_radius == 300),
    T("FACT", "CTDA", item<OskRecCond>("FACX", FACX_.conds, 0).value.f == 4.f),
    T("CLAS", "EDID", edid(0x16) == "ClasTest"),
    T("CLAS", "FULL", strp(row<OskRecClas>("CLAS", 0x16).name) == "Test Warrior"),
    T("CLAS", "DESC", fss(0x16, "DESC") == "Fights"),
    T("CLAS", "DATA", row<OskRecClas>("CLAS", 0x16).teaches == 6 && row<OskRecClas>("CLAS", 0x16).max_training == 75 && row<OskRecClas>("CLAS", 0x16).skill_weights[17] == 4 &&
                      row<OskRecClas>("CLAS", 0x16).voice_points == 9 && row<OskRecClas>("CLAS", 0x16).health_weight == 3),
    T("AVIF", "EDID", strp(row<OskRecAvif>("AVIF", (u32)osk_av_index("OneHanded")).edid) == "AVOneHanded"),
    T("AVIF", "FULL", strp(row<OskRecAvif>("AVIF", (u32)osk_av_index("OneHanded")).name) == "One-handed"),
    T("AVIF", "AVSK", row<OskRecAvif>("AVIF", (u32)osk_av_index("OneHanded")).use_mult == 6.3f && row<OskRecAvif>("AVIF", (u32)osk_av_index("OneHanded")).improve_mult == 2.f),
    T("AVIF", "ANAM", fss(0x17, "ANAM") == "1H"),
    T("CSTY", "EDID", edid(0x18) == "CstyTest"),
    T("CSTY", "CSGD", row<OskRecCsty>("CSTY", 0x18).offensive_mult == 0.75f && row<OskRecCsty>("CSTY", 0x18).avoid_threat_chance == 0.33f),
    T("CSTY", "CSMD", row<OskRecCsty>("CSTY", 0x18).melee[7] == 8.f),
    T("CSTY", "CSME", fsf(0x18, "CSME", 1) == 0.6f),
    T("CSTY", "CSCR", row<OskRecCsty>("CSTY", 0x18).close_stalk_time == 5.f),
    T("CSTY", "CSLR", row<OskRecCsty>("CSTY", 0x18).long_range_strafe_mult == 0.6f),
    T("CSTY", "CSFL", row<OskRecCsty>("CSTY", 0x18).flight[7] == 8.f),
    T("CSTY", "DATA", row<OskRecCsty>("CSTY", 0x18).flags == OSK_CSTY_F_FLANKING),
    T("ECZN", "EDID", edid(0x19) == "EcznTest"),
    T("ECZN", "DATA", row<OskRecEczn>("ECZN", 0x19).owner == 0xC11 && row<OskRecEczn>("ECZN", 0x19).location == 0xC12 && row<OskRecEczn>("ECZN", 0x19).rank == 2 &&
                      row<OskRecEczn>("ECZN", 0x19).min_level == 6 && row<OskRecEczn>("ECZN", 0x19).max_level == 30),
    T("SPGD", "EDID", edid(0x1A) == "SpgdTest"),
    T("SPGD", "DATA", row<OskRecSpgd>("SPGD", 0x1A).gravity_velocity == -1000.f && row<OskRecSpgd>("SPGD", 0x1A).type == OSK_SPGD_SNOW && row<OskRecSpgd>("SPGD", 0x1A).density == 800.f),
    T("SPGD", "ICON", strp(row<OskRecSpgd>("SPGD", 0x1A).texture) == "textures/sky/rain.dds"),
    T("ASPC", "EDID", edid(0x1B) == "AspcTest"),
    T("ASPC", "SNAM", row<OskRecAspc>("ASPC", 0x1B).ambient_sound == 0xC21),
    T("ASPC", "RDAT", row<OskRecAspc>("ASPC", 0x1B).region == 0xC22),
    T("ASPC", "BNAM", row<OskRecAspc>("ASPC", 0x1B).reverb == 0xC23),
    T("REVB", "EDID", edid(0x1C) == "RevbTest"),
    T("REVB", "DATA", row<OskRecRevb>("REVB", 0x1C).decay_time_ms == 2000 && row<OskRecRevb>("REVB", 0x1C).room_filter == -10 && row<OskRecRevb>("REVB", 0x1C).density == 90),
    T("EQUP", "EDID", edid(0x1D) == "EqupTest"),
    T("EQUP", "PNAM", form("EQUP", row<OskRecEqup>("EQUP", 0x1D).parents, 1) == 0xC32),
    T("EQUP", "DATA", row<OskRecEqup>("EQUP", 0x1D).flags == 1),
    T("RELA", "EDID", edid(0x1E) == "RelaTest"),
    T("RELA", "DATA", row<OskRecRela>("RELA", 0x1E).parent == 0x14 && row<OskRecRela>("RELA", 0x1E).rank == 3 && row<OskRecRela>("RELA", 0x1E).flags == OSK_RELA_F_SECRET &&
                      item<OskRecRelxEntry>("RELX", row<OskRecRelx>("RELX", 0x14).entries, 0).other == 0xC41),
    T("ASTP", "EDID", edid(0x1F) == "AstpTest"),
    T("ASTP", "MPRT", strp(row<OskRecAstp>("ASTP", 0x1F).male_parent) == "Father"),
    T("ASTP", "FPRT", strp(row<OskRecAstp>("ASTP", 0x1F).female_parent) == "Mother"),
    T("ASTP", "MCHT", strp(row<OskRecAstp>("ASTP", 0x1F).male_child) == "Son"),
    T("ASTP", "FCHT", strp(row<OskRecAstp>("ASTP", 0x1F).female_child) == "Daughter"),
    T("ASTP", "DATA", row<OskRecAstp>("ASTP", 0x1F).flags == 1),
    T("LCRT", "EDID", strp(row<OskRecLcrt>("LCRT", 0x20).edid) == "LcrtTest"),
    T("LCRT", "CNAM", row<OskRecLcrt>("LCRT", 0x20).color == 0x00112233),
    T("AACT", "EDID", strp(row<OskRecAact>("AACT", 0x21).edid) == "AactTest"),
    T("AACT", "CNAM", row<OskRecAact>("AACT", 0x21).color == 0x00445566),
    T("BPTD", "EDID", edid(0x22) == "BptdTest"),
    T("BPTD", "MODL", strp(row<OskRecBptd>("BPTD", 0x22).model) == "meshes/actors/parts.nif"),
    T("BPTD", "BPTN", strp(PART_.name) == "Head"),
    T("BPTD", "BPNN", strp(PART_.node) == "NPC Head"),
    T("BPTD", "BPNT", strp(PART_.target_node) == "NPC Target"),
    T("BPTD", "BPNI", strp(PART_.ik_start_node) == "NPC Spine"),
    T("BPTD", "BPND", PART_.damage_mult == 1.5f && PART_.part_type == 1 && PART_.actor_value == 24 && PART_.explodable_debris == 0xA01 && PART_.severable_explosion == 0xA04 &&
                      PART_.gore_rot[2] == 6.f && PART_.explodable_impact == 0xA06 && PART_.limb_scale == 1.25f),
    T("BPTD", "NAM1", strp(PART_.limb_model) == "meshes/actors/limb.nif"),
    T("BPTD", "NAM4", strp(PART_.gore_bone) == "GoreBone"),
    T("DUAL", "EDID", edid(0x23) == "DualTest"),
    T("DUAL", "DATA", row<OskRecDual>("DUAL", 0x23).projectile == 0xC51 && row<OskRecDual>("DUAL", 0x23).impact_set == 0xC55 && row<OskRecDual>("DUAL", 0x23).inherit_scale == 3),
    T("EFSH", "EDID", edid(0x24) == "EfshTest"),
    T("EFSH", "ICON", strp(row<OskRecEfsh>("EFSH", 0x24).texture[OSK_EFSH_TEX_FILL]) == "textures/effects/fill.dds"),
    T("EFSH", "ICO2", strp(row<OskRecEfsh>("EFSH", 0x24).texture[OSK_EFSH_TEX_PARTICLE]) == "textures/effects/part.dds"),
    T("EFSH", "NAM7", strp(row<OskRecEfsh>("EFSH", 0x24).texture[OSK_EFSH_TEX_HOLES]) == "textures/effects/holes.dds"),
    T("EFSH", "NAM8", strp(row<OskRecEfsh>("EFSH", 0x24).texture[OSK_EFSH_TEX_MEMBRANE_PALETTE]) == "textures/effects/mpal.dds"),
    T("EFSH", "NAM9", strp(row<OskRecEfsh>("EFSH", 0x24).texture[OSK_EFSH_TEX_PARTICLE_PALETTE]) == "textures/effects/ppal.dds"),
    T("EFSH", "DATA", row<OskRecEfsh>("EFSH", 0x24).d.membrane_src_blend == 5 && row<OskRecEfsh>("EFSH", 0x24).d.fill_full_alpha_time == 0.5f && row<OskRecEfsh>("EFSH", 0x24).data_size == 400),
    T("RFCT", "EDID", edid(0x25) == "RfctTest"),
    T("RFCT", "DATA", row<OskRecRfct>("RFCT", 0x25).art == 0xC61 && row<OskRecRfct>("RFCT", 0x25).shader == 0xC62 && row<OskRecRfct>("RFCT", 0x25).flags == 5),
    T("ANIO", "EDID", edid(0x26) == "AnioTest"),
    T("ANIO", "MODL", strp(row<OskRecAnio>("ANIO", 0x26).model) == "meshes/animobjects/broom.nif"),
    T("ANIO", "BNAM", strp(row<OskRecAnio>("ANIO", 0x26).unload_event) == "AnimObjectUnequip"),
    T("CAMS", "EDID", edid(0x27) == "CamsTest"),
    T("CAMS", "MODL", strp(row<OskRecCams>("CAMS", 0x27).model) == "meshes/cameras/shot.nif"),
    T("CAMS", "MNAM", row<OskRecCams>("CAMS", 0x27).image_space == 0xC71),
    T("CAMS", "DATA", row<OskRecCams>("CAMS", 0x27).action == 2 && row<OskRecCams>("CAMS", 0x27).flags == 8 && row<OskRecCams>("CAMS", 0x27).max_time == 5.f &&
                      row<OskRecCams>("CAMS", 0x27).near_distance == 32.f),
    T("CPTH", "EDID", edid(0x28) == "CpthTest"),
    T("CPTH", "CTDA", item<OskRecCond>("CPTH", row<OskRecCpth>("CPTH", 0x28).conds, 0).value.f == 5.f),
    T("CPTH", "ANAM", row<OskRecCpth>("CPTH", 0x28).parent == 0xC81 && row<OskRecCpth>("CPTH", 0x28).previous == 0xC82),
    T("CPTH", "DATA", row<OskRecCpth>("CPTH", 0x28).zoom == 2),
    T("CPTH", "SNAM", form("CPTH", row<OskRecCpth>("CPTH", 0x28).shots) == 0xC83),
    T("FSTP", "EDID", edid(0x29) == "FstpTest"),
    T("FSTP", "DATA", row<OskRecFstp>("FSTP", 0x29).impact_set == 0xC91),
    T("FSTP", "ANAM", strp(row<OskRecFstp>("FSTP", 0x29).tag) == "FootLeft"),
    T("FSTS", "EDID", edid(0x2A) == "FstsTest"),
    T("FSTS", "XCNT", row<OskRecFsts>("FSTS", 0x2A).set[OSK_FSTS_RUN].count == 2),
    T("FSTS", "DATA", form("FSTS", row<OskRecFsts>("FSTS", 0x2A).set[OSK_FSTS_RUN], 1) == 0xCA3),
    T("EYES", "EDID", edid(0x2B) == "EyesTest"),
    T("EYES", "FULL", strp(row<OskRecEyes>("EYES", 0x2B).name) == "Grey"),
    T("EYES", "ICON", strp(row<OskRecEyes>("EYES", 0x2B).texture) == "textures/actors/eyes.dds"),
    T("EYES", "DATA", row<OskRecEyes>("EYES", 0x2B).flags == 3),
    T("DOBJ", "DNAM", [] {
        const u8 *p = table("DOBJ");
        for (u32 i = 0; p && i < OSK_DOBJ_COUNT; i++)
            if (row<OskRecDobj>("DOBJ", i).tag == tag("GOLD")) return row<OskRecDobj>("DOBJ", i).form == 0xF;
        return false;
    }()),
    T("PERK", "DATA", PERK_.data == 0x01011401 && PENT_.entry_point == 4 && PENT_.function == 3 && PENT_.cond_tabs == 2),
    T("PERK", "NNAM", PERK_.next_perk == 0xCB1),
    T("PERK", "PRKE", PERK_.entries.count == 1 && PENT_.type == OSK_PERK_ENTRY_POINT && PENT_.rank == 1 && PENT_.priority == 9),
    T("PERK", "PRKC", item<OskRecPerkCond>("PRKE", PERK_.conds, 0).tab == 1),
    T("PERK", "CTDA", item<OskRecCond>("PRKE", PERK_.perk_conds, 0).value.f == 20.f && item<OskRecPerkCond>("PRKE", PERK_.conds, 0).cond.value.f == 21.f),
    T("PERK", "EPFT", PENT_.param_type == OSK_PERK_PARAM_FLOAT),
    T("PERK", "EPF2", strp(PENT_.label) == "Harvest"),
    T("PERK", "EPF3", PENT_.stage_or_flags == 6),
    T("PERK", "EPFD", PENT_.value[0] == 1.25f),
    // The entry ends at PRKF: what follows must neither overwrite its parameter nor join its conditions. Without the
    // marker the entry would take in the second EPFT / EPFD / CTDA.
    T("PERK", "PRKF", PENT_.param_type == OSK_PERK_PARAM_FLOAT && PENT_.value[0] == 1.25f && PENT_.cond_count == 1 && PERK_.conds.count == 1 && PERK_.perk_conds.count == 2 &&
                      item<OskRecCond>("PRKE", PERK_.perk_conds, 1).value.f == 22.f),
    T("HDPT", "MODL", row<OskRecHdpt>("HDPT", 0x2E).model_key == osk_path_key("meshes/actors/hair.nif")),
    T("HDPT", "DATA", row<OskRecHdpt>("HDPT", 0x2E).flags == 3),
    T("HDPT", "PNAM", row<OskRecHdpt>("HDPT", 0x2E).type == 3),
    T("HDPT", "HNAM", form("HDPT", row<OskRecHdpt>("HDPT", 0x2E).extra) == 0xCC1),
    T("ARMA", "BOD2", row<OskRecArma>("ARMA", 0x2F).biped_flags == 4),
    T("ARMA", "BODT", row<OskRecArma>("ARMA", 0x30).biped_flags == 8),
    T("ARMA", "RNAM", row<OskRecArma>("ARMA", 0x2F).race == 0xCD1),
    T("ARMA", "DNAM", row<OskRecArma>("ARMA", 0x2F).priority[1] == 6 && row<OskRecArma>("ARMA", 0x2F).weight_slider[0] == 2),
    T("ARMA", "MOD2", row<OskRecArma>("ARMA", 0x2F).model_key[0] == osk_path_key("meshes/armor/m_1.nif")),
    T("ARMA", "MOD3", row<OskRecArma>("ARMA", 0x2F).model_key[1] == osk_path_key("meshes/armor/f_1.nif")),
    T("ARMA", "MODL", form("ARMA", row<OskRecArma>("ARMA", 0x2F).races) == 0xCD2),
};

// ---- magic ----
static Bytes mgef_data() {
    Bytes b = pack(0x4u, 1.5f, 0xD01u, 20, 41, 0u, 0xD02u, 0.1f, 0xD03u, 0xD04u, 25u, 10u, 0.5f, 2.f, 1.f, 0.25f, 5u, 24);
    return cat({b, pack(0xD05u, 0xD06u, 1u, 2u, 25, 0xD07u, 0xD08u, 0xD09u, 1.75f, 0xD0Au, 1.1f, 0xD0Bu),
                pack(0u, 0u, 0xD0Cu, 0xD0Du, 0xD0Eu, 1u, 0.f, 0.f)});
}
static Bytes spell_data(u32 type) { return pack(55u, 0x80000u, type, 0.4f, 1u, 2u, 3.f, 1024.f, 0xD21u); }
static Bytes magic_plugin() {
    Bytes tail(12, 0);  // projectile fields between the sound and the fade duration that have no table column
    Bytes mult = floats({0.f, 1.5f, 1.f, 2.f}), add = floats({0.f, 0.5f, 1.f, 0.25f}), scalar = floats({0.f, 0.5f, 1.f, 0.75f});
    Bytes colour = floats({0.f, 0.1f, 0.2f, 0.3f, 0.4f});
    Bytes proj = pack(h16(2), h16(1), 0.5f, 3000.f, 4096.f, 0xD41u, 0xD42u, 0.f, 0.f, 0.f, 0xD43u, 0xD44u);
    proj = cat({proj, pack(0.f, 1.5f, 20.f, 0u, 0u), pack(0u, 15.f, 10.f, 2.f, 0.25f, 0u)});
    auto imad = [&](u32 form) {  // the ?IAD tags are a byte (track, or track + 0x40 for the additive half) and "IAD"
        return grp("IMAD", form, {
            S("EDID", "ImadTest"), S("DNAM", pack(1u, 2.5f)), S("NAM3", colour), S("TNAM", colour), S("BNAM", scalar), S("VNAM", scalar), S("RNAM", scalar),
            S("WNAM", scalar), S("NAM4", scalar), S("SNAM", floats({0.f, 1.f})), S("UNAM", floats({0.f, 2.f})), S("NAM1", floats({0.f, 3.f})),
            S("NAM2", floats({0.f, 4.f})), S("XNAM", floats({0.f, 5.f})), S("YNAM", floats({0.f, 6.f})),
            S("\x00IAD", mult), S("\x01IAD", mult), S("\x02IAD", mult), S("\x03IAD", mult), S("\x04IAD", mult), S("\x05IAD", mult), S("\x06IAD", mult),
            S("\x07IAD", mult), S("\x11IAD", mult), S("\x12IAD", mult), S("\x13IAD", mult),
            S("\x40IAD", add), S("\x41IAD", add), S("\x42IAD", add), S("\x43IAD", add), S("\x44IAD", add), S("\x45IAD", add), S("\x46IAD", add),
            S("\x47IAD", add), S("\x51IAD", add), S("\x52IAD", add), S("\x53IAD", add)});
    };
    return cat({
        grp("MGEF", 0x10, {S("EDID", "MgefTest"), S("FULL", "Test Fire"), S("KWDA", pack(0xD11u)), S("DATA", mgef_data()), S("SNDD", pack(3u, 0xD12u, 5u, 0xD13u)), S("CTDA", ctda(1.f))}),
        grp("SPEL", 0x11, {S("EDID", "SpelTest"), S("FULL", "Test Bolt"), S("MDOB", pack(0xD22u)), S("ETYP", pack(0xD23u)), S("DESC", "Burns"), S("KWDA", pack(0xD24u)),
                           S("SPIT", spell_data(0)), S("EFID", pack(0x10u)), S("EFIT", efit(25.f, 15, 2)), S("CTDA", ctda(1.f))}),
        grp("SPEL", 0x12, {S("EDID", "DiseTest"), S("FULL", "Test Rot"), S("DESC", "Weakens"), S("SPIT", spell_data(OSK_SPEL_DISEASE)), S("EFID", pack(0x10u)), S("EFIT", efit(7.f, 1, 3)),
                           S("CTDA", ctda(2.f))}),
        grp("SHOU", 0x13, {S("EDID", "ShouTest"), S("FULL", "Test Shout"), S("MDOB", pack(0xD31u)), S("DESC", "Loud"), S("SNAM", pack(0xD32u, 0xD33u, 15.f)), S("SNAM", pack(0xD34u, 0xD35u, 45.f))}),
        grp("WOOP", 0x14, {S("EDID", "WoopTest"), S("FULL", "Fus"), S("TNAM", "Force")}),
        grp("ENCH", 0x15, {S("EDID", "EnchTest"), S("FULL", "Test Ench"), S("ENIT", pack(12, 1u, 1u, 500, 1u, 6u, 0.3f, 0xD36u, 0xD37u)), S("EFID", pack(0x10u)), S("EFIT", efit(9.f, 0, 1)), S("CTDA", ctda(1.f))}),
        grp("PROJ", 0x16, {S("EDID", "ProjTest"), S("FULL", "Test Missile"), S("MODL", "Magic\\Bolt.nif"), S("DATA", proj), S("NAM1", "Magic\\Flash.nif"), S("VNAM", pack(2u)),
                           S("DEST", pack(5, b8(1), b8(0), h16(0))), S("DSTD", pack(b8(0), b8(0), b8(0), b8(4), 0, 0u, 0u, 0)), S("DMDL", "Magic\\Dead.nif")}),
        grp("EXPL", 0x17, {S("EDID", "ExplTest"), S("FULL", "Test Boom"), S("MODL", "Magic\\Boom.nif"), S("EITM", pack(0xD51u)), S("MNAM", pack(0xD52u)),
                           S("DATA", pack(0xD53u, 0xD54u, 0xD55u, 0xD56u, 0xD57u, 0xD58u, 10.f, 40.f, 300.f, 1000.f, 1.f, 0x40u, 0u))}),
        grp("HAZD", 0x18, {S("EDID", "HazdTest"), S("FULL", "Test Fire Pool"), S("MODL", "Magic\\Pool.nif"), S("MNAM", pack(0xD61u)),
                           S("DATA", pack(3u, 128.f, 10.f, 64.f, 0.3f, 0x10u, 0xD62u, 0xD63u, 0xD64u, 0xD65u))}),
        grp("ARTO", 0x19, {S("EDID", "ArtoTest"), S("MODL", "Magic\\Art.nif"), S("DNAM", pack(1u))}),
        grp("LIGH", 0x1A, {S("EDID", "LighTest"), S("FULL", "Test Torch"), S("MODL", "Clutter\\Torch.nif"), S("DATA", pack(240, 512u, 0x00406080u, 2u, 1.5f, 80.f, 1.f, 0.5f, 0.2f, 3.f, 5u, 1.f)),
                           S("FNAM", pack(1.35f)), S("SNAM", pack(0xD71u))}),
        grp("DEBR", 0x1B, {S("EDID", "DebrTest"), S("DATA", cat({pack(b8(75)), zs("Debris\\Rock.nif"), pack(b8(1))}))}),
        grp("IPCT", 0x1C, {S("EDID", "IpctTest"), S("MODL", "Impacts\\Dust.nif"), S("DATA", pack(0.25f, 1u, 15.f, 16.f, 2.f, b8(1), b8(2), h16(0))),
                           S("DODT", pack(10.f, 20.f, 11.f, 21.f, 5.f, 30.f, 1.f, b8(4), b8(1), h16(0), 0x00FFFFFFu)), S("DNAM", pack(0xD81u)), S("ENAM", pack(0xD82u)), S("SNAM", pack(0xD83u)),
                           S("NAM1", pack(0xD84u)), S("NAM2", pack(0xD85u))}),
        grp("IPDS", 0x1D, {S("EDID", "IpdsTest"), S("PNAM", pack(0xD91u, 0x1Cu))}),
        imad(0x1E),
        grp("IMGS", 0x1F, {S("DNAM", pack(0.5f, 100.f, 200.f, h16(3), h16(0)))}),
        grp("ADDN", 0x20, {S("DNAM", pack(h16(12), h16(1)))}),
        grp("CLFM", 0x21, {S("CNAM", pack(0x00203040u))}),
        grp("NPC_", 0x22, {S("EDID", "HairNpc"), S("HCLF", pack(0x21u))}),
        group(tag("CELL"), 0, group(0, 2, group(0, 3, cat({raw("CELL", 0x23, {S("DATA", pack(b8(1)))}),
              group(0x23, 6, group(0x23, 8, raw("ACHR", 0x24, {S("NAME", pack(0x22u)), S("DATA", floats({0, 0, 0, 0, 0, 0}))})))})))),
    });
}
#define MGEF_ row<OskRecMgef>("MGEF", 0x10)
#define SPEL_ row<OskRecSpel>("SPEL", 0x11)
#define DISE_ row<OskRecDise>("DISE", 0x12)
static OskRecImadKey imad_key(u32 track, u32 i) {  // key `i` of a track of the image space modifier
    const OskRecImad &m = row<OskRecImad>("IMAD", 0x1E);
    for (u32 k = 0; k < m.keys.count; k++) {
        const OskRecImadKey e = item<OskRecImadKey>("IMAD", m.keys, k);
        if (e.track == track && !i--) return e;
    }
    return OskRecImadKey{};
}
#define IMAD_PAIR(mult_tag, add_tag, track)                                                                  \
    T("IMAD", mult_tag, imad_key(track, 0).v[0] == 1.5f && imad_key(track, 1).v[0] == 2.f),                  \
    T("IMAD", add_tag, imad_key(track, 0).v[1] == 0.5f && imad_key(track, 1).v[1] == 0.25f)
static const std::vector<Case> kMagic = {
    T("MGEF", "EDID", edid(0x10) == "MgefTest"),
    T("MGEF", "FULL", strp(MGEF_.name) == "Test Fire"),
    T("MGEF", "KWDA", form("MGEF", MGEF_.keywords) == 0xD11),
    T("MGEF", "DATA", MGEF_.flags == 4 && MGEF_.base_cost == 1.5f && MGEF_.assoc_item == 0xD01 && MGEF_.skill == 20 && MGEF_.resist_av == 41 && MGEF_.casting_light == 0xD02 &&
                      MGEF_.hit_shader == 0xD03 && MGEF_.min_skill == 25 && MGEF_.archetype == 5 && MGEF_.actor_value == 24 && MGEF_.projectile == 0xD05 && MGEF_.explosion == 0xD06 &&
                      MGEF_.delivery == 2 && MGEF_.second_av == 25 && MGEF_.hit_art == 0xD08 && MGEF_.skill_usage_mult == 1.75f && MGEF_.enchant_art == 0xD0B &&
                      MGEF_.image_space == 0xD0D && MGEF_.perk == 0xD0E && MGEF_.sound_level == 1),
    T("MGEF", "SNDD", MGEF_.sounds[OSK_MGEF_SND_RELEASE] == 0xD12 && MGEF_.sounds[OSK_MGEF_SND_HIT] == 0xD13),
    T("MGEF", "CTDA", MGEF_.conditions == 1),
    T("SPEL", "EDID", edid(0x11) == "SpelTest"),
    T("SPEL", "FULL", strp(SPEL_.name) == "Test Bolt" && strp(DISE_.name) == "Test Rot"),
    T("SPEL", "MDOB", SPEL_.menu_object == 0xD22),
    T("SPEL", "ETYP", SPEL_.equip_type == 0xD23),
    T("SPEL", "DESC", strp(SPEL_.desc) == "Burns" && strp(DISE_.desc) == "Weakens"),
    T("SPEL", "KWDA", form("SPEL", SPEL_.keywords) == 0xD24),
    T("SPEL", "SPIT", SPEL_.base_cost == 55 && SPEL_.flags == 0x80000 && SPEL_.charge_time == 0.4f && SPEL_.cast_type == 1 && SPEL_.delivery == 2 && SPEL_.cast_duration == 3.f &&
                      SPEL_.range == 1024.f && SPEL_.half_cost_perk == 0xD21 && DISE_.base_cost == 55),
    T("SPEL", "EFID", item<Effect>("SPEL", SPEL_.effects, 0).mgef == 0x10 && item<OskRecDiseEffect>("DISE", DISE_.effects, 0).archetype == 5),
    T("SPEL", "EFIT", item<Effect>("SPEL", SPEL_.effects, 0).magnitude == 25.f && item<OskRecDiseEffect>("DISE", DISE_.effects, 0).magnitude == 7.f),
    T("SPEL", "CTDA", SPEL_.cond_mask == 1 && item<OskRecCond>("DISE", DISE_.conds, 0).value.f == 2.f),
    T("SHOU", "EDID", edid(0x13) == "ShouTest"),
    T("SHOU", "FULL", strp(row<OskRecShou>("SHOU", 0x13).name) == "Test Shout"),
    T("SHOU", "MDOB", row<OskRecShou>("SHOU", 0x13).menu_object == 0xD31),
    T("SHOU", "DESC", strp(row<OskRecShou>("SHOU", 0x13).desc) == "Loud"),
    T("SHOU", "SNAM", row<OskRecShou>("SHOU", 0x13).words[1] == 0xD34 && row<OskRecShou>("SHOU", 0x13).spells[1] == 0xD35 && row<OskRecShou>("SHOU", 0x13).recovery[0] == 15.f),
    T("WOOP", "EDID", edid(0x14) == "WoopTest"),
    T("WOOP", "FULL", strp(row<OskRecWoop>("WOOP", 0x14).name) == "Fus"),
    T("WOOP", "TNAM", strp(row<OskRecWoop>("WOOP", 0x14).translation) == "Force"),
    T("ENCH", "EDID", edid(0x15) == "EnchTest"),
    T("ENCH", "FULL", strp(row<OskRecEnch>("ENCH", 0x15).name) == "Test Ench"),
    T("ENCH", "ENIT", row<OskRecEnch>("ENCH", 0x15).cost == 12 && row<OskRecEnch>("ENCH", 0x15).charge == 500 && row<OskRecEnch>("ENCH", 0x15).type == 6 &&
                      row<OskRecEnch>("ENCH", 0x15).base_enchantment == 0xD36 && row<OskRecEnch>("ENCH", 0x15).worn_restrictions == 0xD37),
    T("ENCH", "EFID", item<Effect>("ENCH", row<OskRecEnch>("ENCH", 0x15).effects, 0).mgef == 0x10),
    T("ENCH", "EFIT", item<Effect>("ENCH", row<OskRecEnch>("ENCH", 0x15).effects, 0).magnitude == 9.f),
    T("ENCH", "CTDA", row<OskRecEnch>("ENCH", 0x15).cond_mask == 1),
    T("PROJ", "EDID", edid(0x16) == "ProjTest"),
    T("PROJ", "FULL", strp(row<OskRecProj>("PROJ", 0x16).name) == "Test Missile"),
    T("PROJ", "MODL", strp(row<OskRecProj>("PROJ", 0x16).model) == "meshes/magic/bolt.nif"),
    T("PROJ", "DATA", row<OskRecProj>("PROJ", 0x16).flags == 2 && row<OskRecProj>("PROJ", 0x16).type == 1 && row<OskRecProj>("PROJ", 0x16).gravity == 0.5f &&
                      row<OskRecProj>("PROJ", 0x16).speed == 3000.f && row<OskRecProj>("PROJ", 0x16).range == 4096.f && row<OskRecProj>("PROJ", 0x16).light == 0xD41 &&
                      row<OskRecProj>("PROJ", 0x16).explosion == 0xD43 && row<OskRecProj>("PROJ", 0x16).sound == 0xD44 && row<OskRecProj>("PROJ", 0x16).impact_force == 20.f),
    T("PROJ", "NAM1", fss(0x16, "NAM1") == "meshes/magic/flash.nif"),
    T("PROJ", "VNAM", fs(0x16, "VNAM") == 2),
    T("PROJ", "DEST", row<OskRecDstr>("DSTR", 0x16).health == 5),
    T("PROJ", "DSTD", STAGE_(0x16, 0).flags == OSK_DSTS_DESTROY),
    T("PROJ", "DMDL", strx(STAGE_(0x16, 0).model) == "meshes/magic/dead.nif"),
    T("EXPL", "EDID", edid(0x17) == "ExplTest"),
    T("EXPL", "FULL", strp(row<OskRecExpl>("EXPL", 0x17).name) == "Test Boom"),
    T("EXPL", "MODL", strp(row<OskRecExpl>("EXPL", 0x17).model) == "meshes/magic/boom.nif"),
    T("EXPL", "EITM", row<OskRecExpl>("EXPL", 0x17).enchantment == 0xD51),
    T("EXPL", "MNAM", fs(0x17, "MNAM") == 0xD52),
    T("EXPL", "DATA", row<OskRecExpl>("EXPL", 0x17).light == 0xD53 && row<OskRecExpl>("EXPL", 0x17).sound2 == 0xD55 && row<OskRecExpl>("EXPL", 0x17).impact_data == 0xD56 &&
                      row<OskRecExpl>("EXPL", 0x17).placed_object == 0xD57 && row<OskRecExpl>("EXPL", 0x17).force == 10.f && row<OskRecExpl>("EXPL", 0x17).damage == 40.f &&
                      row<OskRecExpl>("EXPL", 0x17).radius == 300.f && row<OskRecExpl>("EXPL", 0x17).flags == 0x40),
    T("HAZD", "EDID", edid(0x18) == "HazdTest"),
    T("HAZD", "FULL", strp(row<OskRecHazd>("HAZD", 0x18).name) == "Test Fire Pool"),
    T("HAZD", "MODL", strp(row<OskRecHazd>("HAZD", 0x18).model) == "meshes/magic/pool.nif"),
    T("HAZD", "MNAM", row<OskRecHazd>("HAZD", 0x18).image_space == 0xD61),
    T("HAZD", "DATA", row<OskRecHazd>("HAZD", 0x18).limit == 3 && row<OskRecHazd>("HAZD", 0x18).radius == 128.f && row<OskRecHazd>("HAZD", 0x18).spell == 0xD62 &&
                      row<OskRecHazd>("HAZD", 0x18).sound == 0xD65),
    T("ARTO", "EDID", edid(0x19) == "ArtoTest"),
    T("ARTO", "MODL", strp(row<OskRecArto>("ARTO", 0x19).model) == "meshes/magic/art.nif"),
    T("ARTO", "DNAM", row<OskRecArto>("ARTO", 0x19).art_type == 1),
    T("LIGH", "EDID", edid(0x1A) == "LighTest"),
    T("LIGH", "FULL", strp(row<OskRecLigh>("LIGH", 0x1A).name) == "Test Torch"),
    T("LIGH", "MODL", strp(row<OskRecLigh>("LIGH", 0x1A).model) == "meshes/clutter/torch.nif"),
    T("LIGH", "DATA", row<OskRecLigh>("LIGH", 0x1A).time == 240 && row<OskRecLigh>("LIGH", 0x1A).radius == 512 && row<OskRecLigh>("LIGH", 0x1A).color[0] == 0x80 &&
                      row<OskRecLigh>("LIGH", 0x1A).flags == 2 && row<OskRecLigh>("LIGH", 0x1A).flicker_movement == 3.f),
    T("LIGH", "FNAM", row<OskRecLigh>("LIGH", 0x1A).fade == 1.35f),
    T("LIGH", "SNAM", row<OskRecLigh>("LIGH", 0x1A).sound == 0xD71),
    T("DEBR", "EDID", edid(0x1B) == "DebrTest"),
    T("DEBR", "DATA", item<OskRecDebrModel>("DEBR", row<OskRecDebr>("DEBR", 0x1B).models, 0).percentage == 75 && item<OskRecDebrModel>("DEBR", row<OskRecDebr>("DEBR", 0x1B).models, 0).flags == 1 &&
                      strp(item<OskRecDebrModel>("DEBR", row<OskRecDebr>("DEBR", 0x1B).models, 0).model) == "meshes/debris/rock.nif"),
    T("IPCT", "EDID", fss(0x1C, "EDID") == "IpctTest"),
    T("IPCT", "MODL", strp(row<OskRecIpds>("IPDS", 0x1D).model) == "meshes/impacts/dust.nif"),
    T("IPCT", "DATA", fsf(0x1C, "DATA", 0) == 0.25f && fs(0x1C, "DATA", 1) == 1 && fsf(0x1C, "DATA", 4) == 2.f && fs(0x1C, "DATA", 6) == 2),
    T("IPCT", "DODT", fsf(0x1C, "DODT", 1) == 20.f && fs(0x1C, "DODT", 7) == 4 && fs(0x1C, "DODT", 9) == 0x00FFFFFF),
    T("IPCT", "DNAM", fs(0x1C, "DNAM") == 0xD81),
    T("IPCT", "ENAM", fs(0x1C, "ENAM") == 0xD82),
    T("IPCT", "NAM1", fs(0x1C, "NAM1") == 0xD84),
    T("IPCT", "NAM2", fs(0x1C, "NAM2") == 0xD85),
    T("IPDS", "EDID", edid(0x1D) == "IpdsTest"),
    T("IPDS", "PNAM", row<OskRecIpds>("IPDS", 0x1D).materials == 1),
    T("IMAD", "EDID", edid(0x1E) == "ImadTest"),
    T("IMAD", "DNAM", row<OskRecImad>("IMAD", 0x1E).flags == 1 && row<OskRecImad>("IMAD", 0x1E).duration == 2.5f),
    T("IMAD", "NAM3", imad_key(OSK_IMAD_FADE, 0).v[3] == 0.4f),
    T("IMAD", "TNAM", imad_key(OSK_IMAD_TINT, 0).v[0] == 0.1f),
    T("IMAD", "BNAM", imad_key(OSK_IMAD_BLUR, 1).v[0] == 0.75f),
    T("IMAD", "VNAM", imad_key(OSK_IMAD_DOUBLE, 1).v[0] == 0.75f),
    T("IMAD", "RNAM", imad_key(OSK_IMAD_RADIAL, 1).v[0] == 0.75f),
    T("IMAD", "WNAM", imad_key(OSK_IMAD_DOF, 1).v[0] == 0.75f),
    T("IMAD", "NAM4", imad_key(OSK_IMAD_MOTION, 1).v[0] == 0.75f),
    T("IMAD", "SNAM", fsf(0x1E, "SNAM", 1) == 1.f),
    T("IMAD", "UNAM", fsf(0x1E, "UNAM", 1) == 2.f),
    T("IMAD", "NAM1", fsf(0x1E, "NAM1", 1) == 3.f),
    T("IMAD", "NAM2", fsf(0x1E, "NAM2", 1) == 4.f),
    T("IMAD", "XNAM", fsf(0x1E, "XNAM", 1) == 5.f),
    T("IMAD", "YNAM", fsf(0x1E, "YNAM", 1) == 6.f),
    IMAD_PAIR("\x00IAD", "\x40IAD", OSK_IMAD_EYE_ADAPT),
    IMAD_PAIR("\x01IAD", "\x41IAD", OSK_IMAD_BLOOM_RADIUS),
    IMAD_PAIR("\x02IAD", "\x42IAD", OSK_IMAD_BLOOM_THRESHOLD),
    IMAD_PAIR("\x03IAD", "\x43IAD", OSK_IMAD_BLOOM_SCALE),
    IMAD_PAIR("\x04IAD", "\x44IAD", OSK_IMAD_LUM_MIN),
    IMAD_PAIR("\x05IAD", "\x45IAD", OSK_IMAD_LUM_MAX),
    IMAD_PAIR("\x06IAD", "\x46IAD", OSK_IMAD_SUNLIGHT),
    IMAD_PAIR("\x07IAD", "\x47IAD", OSK_IMAD_SKY),
    IMAD_PAIR("\x11IAD", "\x51IAD", OSK_IMAD_SATURATION),
    IMAD_PAIR("\x12IAD", "\x52IAD", OSK_IMAD_BRIGHTNESS),
    IMAD_PAIR("\x13IAD", "\x53IAD", OSK_IMAD_CONTRAST),
    T("IMGS", "DNAM", fsf(0x1F, "DNAM", 0) == 0.5f && fsf(0x1F, "DNAM", 2) == 200.f && fs(0x1F, "DNAM", 3) == 3),
    T("ADDN", "DNAM", fs(0x20, "DNAM", 0) == 12 && fs(0x20, "DNAM", 1) == 1),
    T("CLFM", "CNAM", row<OskRecNpcLook>("NPCA", 0x22).hair_color[0] == 0x40 && row<OskRecNpcLook>("NPCA", 0x22).hair_color[3] == 1),
};

// ---- quests, dialogue, scenes, story manager ----
static Bytes quests_plugin() {
    return cat({
        grp("GLOB", 0x10, {S("EDID", "GlobTest"), S("FNAM", pack(b8('f'))), S("FLTV", pack(7.5f))}),
        grp("KYWD", 0x11, {S("EDID", "KwTest")}),
        grp("QUST", 0x20, {
            S("EDID", "QustTest"), S("FULL", "Test Errand"), S("DNAM", pack(h16(0x11), b8(60), b8(0), 0u, 6u)), S("ENAM", "LEVL"), S("QTGL", pack(0x10u)),
            S("CTDA", ctda(1.f)), S("CIS1", "first"), S("NEXT"), S("CTDA", ctda(2.f)), S("CIS2", "second"),
            S("INDX", pack(h16(10), b8(2), b8(0))), S("QSDT", pack(b8(1))), S("CTDA", ctda(3.f)), S("CNAM", "I should look around"), S("NAM0", pack(0x21u)),
            S("QOBJ", pack(h16(10))), S("FNAM", pack(1u)), S("NNAM", "Look around"), S("QSTA", pack(1, 1u)), S("CTDA", ctda(4.f)),
            S("ALST", pack(1u)), S("ALID", "Owner"), S("FNAM", pack(0x2u)), S("ALFI", pack(2u)), S("ALFR", pack(0x14u)), S("ALUA", pack(0xE01u)), S("ALFA", pack(5)), S("KNAM", pack(0xE02u)),
            S("ALRT", pack(0xE03u)), S("ALEQ", pack(0xE04u)), S("ALEA", pack(6)), S("ALCO", pack(0xE05u)), S("ALCA", pack(3u)), S("ALCL", pack(0xE06u)), S("ALNA", pack(50u)), S("ALNT", pack(2u)),
            S("ALDN", pack(0xE07u)), S("ALFE", "LEVL"), S("ALFD", pack(0x3152u)), S("ALSP", pack(0xE08u)), S("ALFC", pack(0xE09u)), S("ALPC", pack(0xE0Au)), S("KWDA", pack(0x11u)),
            S("CNTO", pack(0xE0Bu, 3)), S("ECOR", pack(0xE0Cu)), S("SPOR", pack(0xE0Du)), S("VTCK", pack(0xE0Eu)), S("CTDA", ctda(5.f)), S("ALED"),
            S("ALLS", pack(2u)), S("ALID", "Place"), S("ALFL", pack(0x30u)), S("ALED")}),
        grp("QUST", 0x22, {S("EDID", "RoleQuest"), S("ALST", pack(1u)), S("KNAM", pack(0xE12u)), S("ALED"), S("ALST", pack(2u)), S("ALRT", pack(0xE13u)), S("ALED"),
                           S("ALST", pack(3u)), S("ALFA", pack(7)), S("ALED"), S("ALST", pack(4u)), S("ALEA", pack(8)), S("ALED"), S("ALST", pack(5u)), S("ALFE", "LEVL"), S("ALED")}),
        grp("LCTN", 0x30, {S("EDID", "LctnTest"), S("FULL", "Test Hold"), S("KWDA", pack(0x11u)), S("PNAM", pack(0xE21u)), S("MNAM", pack(0xE22u)), S("LCSR", pack(0xE23u, 0x14u, 0xE24u, h16(1), h16(2))),
                           S("LCUN", pack(0xE25u, 0xE26u, 0xE27u)), S("CNAM", pack(0x00808080u)), S("FNAM", pack(0xE28u)), S("NAM0", pack(0xE29u)), S("NAM1", pack(0xE2Au)), S("RNAM", pack(900.f))}),
        grp("LCTN", 0x31, {S("EDID", "LctnMore"), S("ACSR", pack(0xE31u, 0xE32u, 0xE33u, h16(0), h16(0))), S("ACUN", pack(0xE34u, 0xE35u, 0xE36u))}),
        grp("DLBR", 0x40, {S("EDID", "DlbrTest"), S("QNAM", pack(0x20u)), S("TNAM", pack(1u)), S("DNAM", pack(3u)), S("SNAM", pack(0x41u))}),
        group(tag("DIAL"), 0, cat({raw("DIAL", 0x41, {S("EDID", "DialTest"), S("FULL", "About work"), S("PNAM", pack(50.f)), S("BNAM", pack(0x40u)), S("QNAM", pack(0x20u)),
                                                      S("DATA", pack(b8(1), b8(2), h16(61))), S("SNAM", "HELO")}),
            group(0x41, 7, cat({raw("INFO", 0x42, {
                S("EDID", "InfoTest"), S("ENAM", pack(h16(4), h16(24))), S("PNAM", pack(0x43u)), S("CNAM", pack(b8(2))), S("TCLT", pack(0x41u)), S("DNAM", pack(0xE41u)),
                S("TRDT", pack(5u, 80u, 0u, b8(1), b8(0), h16(0), 0xE42u, 0u)), S("NAM1", "Need something?"), S("SNAM", pack(0xE43u)), S("LNAM", pack(0xE44u)), S("CTDA", ctda(6.f)), S("CIS1", "alpha"),
                S("CTDA", ctda(6.5f)), S("CIS2", "beta"), S("RNAM", "What do you need?"), S("ANAM", pack(0xE45u)), S("TWAT", pack(0xE46u)), S("ONAM", pack(0xE47u))}),
                raw("INFO", 0x43, {S("EDID", "InfoOld"), S("DATA", pack(h16(0), h16(1), 0.f))})})),
            // the lines' order: 0x47 0x48 as they come, 0x49 after 0x47, 0x4A before all
            raw("DIAL", 0x46, {S("EDID", "DialOrder"), S("QNAM", pack(0x20u)), S("SNAM", "HELO")}),
            group(0x46, 7, cat({raw("INFO", 0x47, {S("NAM1", "a")}), raw("INFO", 0x48, {S("NAM1", "b")}), raw("INFO", 0x49, {S("PNAM", pack(0x47u))}),
                                raw("INFO", 0x4A, {S("PNAM", pack(0u))})}))})),
        grp("DLVW", 0x45, {S("EDID", "DlvwTest"), S("QNAM", pack(0x20u)), S("BNAM", pack(0x40u)), S("BNAM", pack(0xE51u)), S("TNAM", pack(0x41u)), S("ENAM", pack(2u)), S("DNAM", pack(b8(1)))}),
        grp("SCEN", 0x50, {
            S("EDID", "ScenTest"), S("FNAM", pack(3u)), S("HNAM"), S("NAM0", "Start"), S("CTDA", ctda(7.f)), S("CIS1", "gate"), S("NEXT"), S("CTDA", ctda(8.f)), S("CIS2", "done"), S("NEXT"), S("HNAM"),
            S("ALID", pack(4u)), S("LNAM", pack(5u)), S("ANAM", pack(h16(2))), S("ALID", pack(4)), S("INAM", pack(1u)), S("FNAM", pack(0x8000u)), S("SNAM", pack(2u)), S("ENAM", pack(3u)), S("SNAM", pack(4.5f)),
            S("PNAM", pack(0x60u)), S("DATA", pack(0x41u)), S("HTID", pack(6)), S("DMAX", pack(9.f)), S("DMIN", pack(1.5f)), S("DEMO", pack(5u)), S("DEVA", pack(40u)), S("ANAM"),
            S("PNAM", pack(0x20u)), S("CTDA", ctda(9.f)), S("CIS1", "whole"), S("VNAM", pack(7u))}),
        grp("SMBN", 0x70, {S("EDID", "SmbnTest"), S("PNAM", pack(0x71u)), S("SNAM", pack(0x72u)), S("DNAM", pack(1u)), S("XNAM", pack(4u)), S("CTDA", ctda(10.f)), S("CIS1", "branch"), S("CTDA", ctda(10.5f)), S("CIS2", "two")}),
        grp("SMEN", 0x71, {S("EDID", "SmenTest"), S("PNAM", pack(0x73u)), S("SNAM", pack(0x74u)), S("DNAM", pack(2u)), S("XNAM", pack(5u)), S("ENAM", "LEVL"), S("CTDA", ctda(11.f))}),
        grp("SMQN", 0x72, {S("EDID", "SmqnTest"), S("PNAM", pack(0x70u)), S("SNAM", pack(0x75u)), S("DNAM", pack(3u)), S("XNAM", pack(6u)), S("CTDA", ctda(12.f)), S("NNAM", pack(0x20u))}),
        grp("SMQN", 0x76, {S("EDID", "SmqnMax"), S("MNAM", pack(8u))}),
        grp("VTYP", 0x80, {S("EDID", "VtypTest"), S("DNAM", pack(b8(3)))}),
        grp("FLST", 0x81, {S("LNAM", pack(0x11u)), S("LNAM", pack(0x20u))}),
        grp("MESG", 0x82, {S("EDID", "MesgTest"), S("QNAM", pack(0x20u)), S("TNAM", pack(5u))}),
        grp("COLL", 0x83, {S("EDID", "CollTest"), S("DESC", "Clutter"), S("FNAM", pack(0x00010203u)), S("GNAM", pack(6u)), S("MNAM", "L_CLUTTER"), S("CNAM", pack(0xE61u))}),
        group(tag("CELL"), 0, group(0, 2, group(0, 3, cat({raw("CELL", 0x12, {S("DATA", pack(b8(1)))}), group(0x12, 6, group(0x12, 8, raw("REFR", 0x14, {S("NAME", pack(0x13u))}, esm::REC_PERSISTENT)))})))),
    });
}
#define QUST_ row<OskRecQust>("QUST", 0x20)
#define QCND_ row<OskRecQcnd>("QCND", 0x20)
#define DIAL_ row<OskRecDial>("DIAL", 0x41)
#define INFO_ row<OskRecInfo>("INFO", 0x42)
#define DLVW_ row<OskRecDlvw>("DLVW", 0x45)
#define SCEN_ row<OskRecScen>("SCEN", 0x50)
#define SACT_ item<OskRecSceneAction>("SCEN", SCEN_.actions, 0)
#define SPHA_ item<OskRecScenePhase>("SCEN", SCEN_.phases, 0)
#define SCAX_ item<OskRecSceneActionX>("SCAX", row<OskRecScax>("SCAX", 0x50).actions, 0)
#define SMND_(id) row<OskRecSmnd>("SMND", id)
static OskRecQuestAlias alias(u32 i, u32 quest = 0x20) { return item<OskRecQuestAlias>("QUST", row<OskRecQust>("QUST", quest).aliases, i); }
static bool extra(u32 kind, u32 form_id, s32 count) {  // the quest's alias 1 has this spell / item / faction / package / keyword
    const OskRecList l = row<OskRecQuestAliasExtras>("QALX", 0x20).extras;
    for (u32 i = 0; i < l.count; i++) {
        const OskRecQuestAliasExtra e = item<OskRecQuestAliasExtra>("QALX", l, i);
        if (e.alias == 1 && e.kind == kind && e.form == form_id && e.count == count) return true;
    }
    return false;
}
static const std::vector<Case> kQuests = {
    T("GLOB", "EDID", edid(0x10) == "GlobTest"),
    T("GLOB", "FNAM", row<OskRecGlob>("GLOB", 0x10).type == 'f'),
    T("GLOB", "FLTV", row<OskRecGlob>("GLOB", 0x10).value == 7.5f),
    T("QUST", "EDID", strp(QUST_.edid) == "QustTest"),
    T("QUST", "FULL", strp(QUST_.name) == "Test Errand"),
    T("QUST", "DNAM", QUST_.flags == 0x11 && QUST_.priority == 60 && QUST_.type == 6),
    T("QUST", "ENAM", QUST_.event == tag("LEVL")),
    T("QUST", "QTGL", form("QUST", QUST_.globals) == 0x10),
    T("QUST", "CTDA", cond(QCND_.dialogue).value.f == 1.f && cond(QCND_.event).value.f == 2.f && cond(item<OskRecQuestLogCond>("QCND", QCND_.logs, 0).cond).value.f == 3.f &&
                      cond(item<OskRecQuestTargetCond>("QCND", QCND_.targets, 0).cond).value.f == 4.f && cond(item<OskRecQuestAliasCond>("QCND", QCND_.aliases, 0).cond).value.f == 5.f),
    T("QUST", "NEXT", QCND_.dialogue.count == 1 && QCND_.event.count == 1),
    T("QUST", "CIS1", strd(cond(QCND_.dialogue).str) == "first"),
    T("QUST", "CIS2", strd(cond(QCND_.event).str) == "second"),
    T("QUST", "INDX", item<OskRecQuestStage>("QUST", QUST_.stages, 0).index == 10 && item<OskRecQuestStage>("QUST", QUST_.stages, 0).flags == 2),
    T("QUST", "QSDT", item<OskRecQuestLog>("QUST", QUST_.logs, 0).stage == 10 && item<OskRecQuestLog>("QUST", QUST_.logs, 0).flags == 1),
    T("QUST", "CNAM", strl(item<OskRecQuestLog>("QUST", QUST_.logs, 0).text) == "I should look around"),
    T("QUST", "NAM0", item<OskRecQuestLog>("QUST", QUST_.logs, 0).next_quest == 0x21),
    T("QUST", "QOBJ", item<OskRecQuestObjective>("QUST", QUST_.objectives, 0).index == 10),
    T("QUST", "FNAM", item<OskRecQuestObjective>("QUST", QUST_.objectives, 0).flags == 1 && alias(0).flags == 2),
    T("QUST", "NNAM", strp(item<OskRecQuestObjective>("QUST", QUST_.objectives, 0).text) == "Look around"),
    T("QUST", "QSTA", item<OskRecQuestTarget>("QUST", QUST_.targets, 0).alias == 1 && item<OskRecQuestTarget>("QUST", QUST_.targets, 0).flags == 1),
    T("QUST", "ALST", alias(0).id == 1 && alias(0).kind == OSK_QALIAS_REF),
    T("QUST", "ALLS", alias(1).id == 2 && alias(1).kind == OSK_QALIAS_LOC),
    T("QUST", "ALID", strp(alias(0).name) == "Owner" && strp(alias(1).name) == "Place"),
    T("QUST", "ALFI", alias(0).force_into == 2),
    T("QUST", "ALFR", alias(0).forced == 0x14 && alias(0).resolved == 0x14),
    T("QUST", "ALFL", alias(1).forced == 0x30),
    T("QUST", "ALUA", alias(0).unique_actor == 0xE01),
    T("QUST", "KNAM", alias(0, 0x22).ref_type == 0xE12),
    T("QUST", "ALRT", alias(1, 0x22).ref_type == 0xE13),
    T("QUST", "ALFA", alias(2, 0x22).alias_ref == 7),
    T("QUST", "ALEA", alias(3, 0x22).alias_ref == 8),
    T("QUST", "ALFE", alias(4, 0x22).fill == OSK_QFILL_FROM_EVENT),
    T("QUST", "ALEQ", alias(0).ext_quest == 0xE04),
    T("QUST", "ALCO", alias(0).create_obj == 0xE05),
    T("QUST", "ALCA", alias(0).create_at == 3),
    T("QUST", "ALDN", alias(0).display_name == 0xE07),
    T("QUST", "ALFD", item<OskRecQuestAliasCond>("QCND", QCND_.aliases, 0).event_data == ('R' | '1' << 8)),
    T("QUST", "ALSP", extra(OSK_QALX_SPELL, 0xE08, 1)),
    T("QUST", "ALFC", extra(OSK_QALX_FACTION, 0xE09, 1)),
    T("QUST", "ALPC", extra(OSK_QALX_PACKAGE, 0xE0A, 1)),
    T("QUST", "KWDA", extra(OSK_QALX_KEYWORD, 0x11, 1)),
    T("QUST", "CNTO", extra(OSK_QALX_ITEM, 0xE0B, 3)),
    T("QUST", "ALCL", fs(0x20, "ALCL", 0, 1) == 0xE06),
    T("QUST", "ALNA", fs(0x20, "ALNA", 0, 1) == 50),
    T("QUST", "ALNT", fs(0x20, "ALNT", 0, 1) == 2),
    T("QUST", "ECOR", fs(0x20, "ECOR", 0, 1) == 0xE0C),
    T("QUST", "SPOR", fs(0x20, "SPOR", 0, 1) == 0xE0D),
    T("QUST", "VTCK", fs(0x20, "VTCK", 0, 1) == 0xE0E),
    T("QUST", "ALED", QCND_.aliases.count == 1 && item<OskRecQuestAliasCond>("QCND", QCND_.aliases, 0).cond.count == 1),
    T("LCTN", "EDID", edid(0x30) == "LctnTest"),
    T("LCTN", "FULL", strp(row<OskRecLctn>("LCTN", 0x30).name) == "Test Hold"),
    T("LCTN", "KWDA", form("LCTN", row<OskRecLctn>("LCTN", 0x30).keywords) == 0x11),
    T("LCTN", "PNAM", row<OskRecLctn>("LCTN", 0x30).parent == 0xE21),
    T("LCTN", "MNAM", row<OskRecLctn>("LCTN", 0x30).marker == 0xE22),
    T("LCTN", "LCSR", pair("LCTN", row<OskRecLctn>("LCTN", 0x30).refs) == Pair{0xE23, 0x14}),
    T("LCTN", "ACSR", pair("LCTN", row<OskRecLctn>("LCTN", 0x31).refs) == Pair{0xE31, 0xE32}),
    T("LCTN", "LCUN", pair("LCTN", row<OskRecLctn>("LCTN", 0x30).uniques) == Pair{0xE25, 0xE26}),
    T("LCTN", "ACUN", pair("LCTN", row<OskRecLctn>("LCTN", 0x31).uniques) == Pair{0xE34, 0xE35}),
    T("LCTN", "CNAM", fs(0x30, "CNAM") == 0x00808080),
    T("LCTN", "FNAM", fs(0x30, "FNAM") == 0xE28),
    T("LCTN", "NAM0", fs(0x30, "NAM0") == 0xE29),
    T("LCTN", "NAM1", fs(0x30, "NAM1") == 0xE2A),
    T("LCTN", "RNAM", fsf(0x30, "RNAM") == 900.f),
    T("DLBR", "EDID", fss(0x40, "EDID") == "DlbrTest"),
    T("DLBR", "QNAM", fs(0x40, "QNAM") == 0x20),
    T("DLBR", "TNAM", fs(0x40, "TNAM") == 1),
    T("DLBR", "DNAM", (DIAL_.branch_flags & 0xFF) == 3),
    T("DLBR", "SNAM", (DIAL_.branch_flags & OSK_DIAL_BRANCH_START) != 0),
    T("DIAL", "EDID", strp(DIAL_.edid) == "DialTest"),
    T("DIAL", "FULL", strp(DIAL_.name) == "About work"),
    T("DIAL", "PNAM", DIAL_.priority == 50.f),
    T("DIAL", "BNAM", DIAL_.branch == 0x40),
    T("DIAL", "QNAM", DIAL_.quest == 0x20),
    T("DIAL", "DATA", DIAL_.dflags == 1 && DIAL_.category == 2 && DIAL_.subtype_id == 61),
    T("DIAL", "SNAM", DIAL_.subtype == tag("HELO")),
    T("INFO", "EDID", edid(0x42) == "InfoTest"),
    T("INFO", "ENAM", INFO_.flags == 4 && INFO_.reset_hours == 24),
    T("INFO", "DATA", row<OskRecInfo>("INFO", 0x43).flags == 1),
    T("INFO", "PNAM", INFO_.prev == 0x43),
    T("INFO", "PNAM", info_order(0x46) == std::vector<u32>({0x4A, 0x47, 0x49, 0x48})),
    T("INFO", "CNAM", fs(0x42, "CNAM") == 2),
    T("INFO", "TCLT", form("INFO", INFO_.choices) == 0x41),
    T("INFO", "DNAM", INFO_.shared == 0xE41),
    T("INFO", "TRDT", item<OskRecInfoResponse>("INFO", INFO_.responses, 0).emotion == (5 | 80 << 8) && item<OskRecInfoResponse>("INFO", INFO_.responses, 0).number == 1 &&
                      item<OskRecInfoResponse>("INFO", INFO_.responses, 0).sound == 0xE42),
    T("INFO", "NAM1", strd(item<OskRecInfoResponse>("INFO", INFO_.responses, 0).text) == "Need something?"),
    T("INFO", "SNAM", fs(0x42, "SNAM") == 0xE43),
    T("INFO", "LNAM", fs(0x42, "LNAM") == 0xE44),
    T("INFO", "CTDA", cond(INFO_.cond).value.f == 6.f && cond(INFO_.cond).param1 == 7),
    T("INFO", "CIS1", strd(cond(INFO_.cond, 0).str) == "alpha"),
    T("INFO", "CIS2", strd(cond(INFO_.cond, 1).str) == "beta"),
    T("INFO", "RNAM", strp(INFO_.prompt) == "What do you need?"),
    T("INFO", "ANAM", INFO_.speaker == 0xE45),
    T("INFO", "TWAT", fs(0x42, "TWAT") == 0xE46),
    T("INFO", "ONAM", fs(0x42, "ONAM") == 0xE47),
    T("DLVW", "EDID", strp(DLVW_.edid) == "DlvwTest"),
    T("DLVW", "QNAM", DLVW_.quest == 0x20),
    T("DLVW", "BNAM", DLVW_.branches.count == 2 && form("DLVW", DLVW_.branches, 1) == 0xE51),
    T("DLVW", "TNAM", form("DLVW", DLVW_.topics) == 0x41),
    T("DLVW", "ENAM", DLVW_.category == 2),
    T("DLVW", "DNAM", DLVW_.show_all_text == 1),
    T("SCEN", "EDID", edid(0x50) == "ScenTest"),
    T("SCEN", "FNAM", SCEN_.flags == 3 && SACT_.flags == OSK_SCEN_AF_FACE_TARGET),
    T("SCEN", "HNAM", SCEN_.phases.count == 1),
    T("SCEN", "NAM0", strp(SPHA_.name) == "Start"),
    T("SCEN", "CTDA", cond(SPHA_.start).value.f == 7.f && cond(SPHA_.done).value.f == 8.f && cond(SCEN_.cond).value.f == 9.f),
    T("SCEN", "NEXT", SPHA_.start.count == 1 && SPHA_.done.count == 1),
    T("SCEN", "CIS1", strd(cond(SPHA_.start).str) == "gate" && strd(cond(SCEN_.cond).str) == "whole"),
    T("SCEN", "CIS2", strd(cond(SPHA_.done).str) == "done"),
    T("SCEN", "ALID", pair("SCEN", SCEN_.actors)[0] == 4 && SACT_.actor == 4),
    T("SCEN", "LNAM", pair("SCEN", SCEN_.actors)[1] == 5),
    T("SCEN", "ANAM", SCEN_.actions.count == 1 && SACT_.type == OSK_SCEN_ACT_TIMER),
    T("SCEN", "INAM", SACT_.index == 1),
    T("SCEN", "SNAM", SACT_.start_phase == 2 && SACT_.timer == 4.5f),
    T("SCEN", "ENAM", SACT_.end_phase == 3),
    T("SCEN", "PNAM", SCEN_.quest == 0x20),
    T("SCEN", "DATA", SACT_.topic == 0x41),
    T("SCEN", "HTID", SCAX_.headtrack == 6),
    T("SCEN", "DMAX", SCAX_.delay_max == 9.f),
    T("SCEN", "DMIN", SCAX_.delay_min == 1.5f),
    T("SCEN", "DEMO", (SCAX_.emotion & 0xFF) == 5),
    T("SCEN", "DEVA", SCAX_.emotion >> 8 == 40),
    T("SCEN", "VNAM", fs(0x50, "VNAM") == 7),
    T("SMBN", "EDID", edid(0x70) == "SmbnTest"),
    T("SMBN", "PNAM", SMND_(0x70).parent == 0x71 && SMND_(0x70).type == OSK_SM_BRANCH),
    T("SMBN", "SNAM", SMND_(0x70).prev == 0x72),
    T("SMBN", "DNAM", SMND_(0x70).flags == 1),
    T("SMBN", "XNAM", SMND_(0x70).max_quests == 4),
    T("SMBN", "CTDA", cond(SMND_(0x70).cond).value.f == 10.f),
    T("SMBN", "CIS1", strd(cond(SMND_(0x70).cond, 0).str) == "branch"),
    T("SMBN", "CIS2", strd(cond(SMND_(0x70).cond, 1).str) == "two"),
    T("SMEN", "EDID", edid(0x71) == "SmenTest"),
    T("SMEN", "PNAM", SMND_(0x71).parent == 0x73 && SMND_(0x71).type == OSK_SM_EVENT),
    T("SMEN", "SNAM", SMND_(0x71).prev == 0x74),
    T("SMEN", "DNAM", SMND_(0x71).flags == 2),
    T("SMEN", "XNAM", SMND_(0x71).max_quests == 5),
    T("SMEN", "ENAM", SMND_(0x71).event == tag("LEVL")),
    T("SMEN", "CTDA", cond(SMND_(0x71).cond).value.f == 11.f),
    T("SMQN", "EDID", edid(0x72) == "SmqnTest"),
    T("SMQN", "PNAM", SMND_(0x72).parent == 0x70),
    T("SMQN", "SNAM", SMND_(0x72).prev == 0x75),
    T("SMQN", "DNAM", SMND_(0x72).flags == 3),
    T("SMQN", "XNAM", SMND_(0x72).max_quests == 6),
    T("SMQN", "MNAM", SMND_(0x76).max_quests == 8),
    T("SMQN", "CTDA", cond(SMND_(0x72).cond).value.f == 12.f),
    T("SMQN", "NNAM", form("SMND", SMND_(0x72).quests) == 0x20),
    T("VTYP", "EDID", strd(row<OskRecVtyp>("VTYP", 0x80).edid) == "vtyptest"),
    T("VTYP", "DNAM", fs(0x80, "DNAM") == 3),
    T("FLST", "LNAM", form("FLST", row<OskRecFlst>("FLST", 0x81).forms, 1) == 0x20),
    T("MESG", "EDID", fss(0x82, "EDID") == "MesgTest"),
    T("MESG", "QNAM", fs(0x82, "QNAM") == 0x20),
    T("MESG", "TNAM", fs(0x82, "TNAM") == 5),
    T("COLL", "EDID", fss(0x83, "EDID") == "CollTest"),
    T("COLL", "DESC", fss(0x83, "DESC") == "Clutter"),
    T("COLL", "FNAM", fs(0x83, "FNAM") == 0x00010203),
    T("COLL", "GNAM", fs(0x83, "GNAM") == 6),
    T("COLL", "MNAM", fss(0x83, "MNAM") == "L_CLUTTER"),
    T("COLL", "CNAM", fs(0x83, "CNAM") == 0xE61),
};

// ---- cells ----
// An interior cell with its references in their groups.
static Bytes interior(u32 form_id, std::initializer_list<Sub> subs, const Bytes &persistent, const Bytes &temporary = {}) {
    const Bytes kids = cat({group(form_id, 8, persistent), group(form_id, 9, temporary)});
    return group(tag("CELL"), 0, group(0, 2, group(0, 3, cat({raw("CELL", form_id, subs), group(form_id, 6, kids)}))));
}

// ---- placed references and the other subrecord tables ----
static Bytes bounds(int n) { return pack((s16)-n, (s16)-n, (s16)-n, (s16)n, (s16)n, (s16)n); }
static Bytes placed_plugin() {
    const Bytes at = pack(10.f, 20.f, 30.f, 0.1f, 0.2f, 0.3f);
    const Bytes refs = cat({
        raw("PGRE", 0x200, {S("EDID", "PgreRef"), S("VMAD", vmad("TrapGrenade")), S("NAME", pack(0xF01u)), S("XOWN", pack(0xF02u)),
                            S("XESP", pack(0xF03u, 1u)), S("XSCL", pack(1.5f)), S("DATA", at)}, 0x400),
        raw("PHZD", 0x201, {S("EDID", "PhzdRef"), S("VMAD", vmad("TrapHazard")), S("NAME", pack(0xF04u)),
                            S("XOWN", pack(0xF05u)), S("XESP", pack(0xF06u, 2u)), S("XSCL", pack(2.5f)), S("DATA", at)}, 0x800),
        raw("PMIS", 0x202, {S("NAME", pack(0xF07u)), S("DATA", at)}), raw("PARW", 0x203, {S("NAME", pack(0xF08u)), S("DATA", at)}),
        raw("PBEA", 0x204, {S("NAME", pack(0xF09u)), S("DATA", at)}), raw("PFLA", 0x205, {S("NAME", pack(0xF0Au)), S("DATA", at)}),
        raw("PCON", 0x206, {S("NAME", pack(0xF0Bu)), S("DATA", at)}), raw("PBAR", 0x207, {S("NAME", pack(0xF0Cu)), S("DATA", at)}),
        raw("REFR", 0x210, {S("NAME", pack(0x120u)), S("VMAD", vmad("RefScript")), S("XACT", pack(3u)), S("XALP", pack(b8(7), b8(9))), S("XAPD", pack(b8(1))),
                            S("XAPR", pack(0xF11u, 2.5f)), S("XCNT", pack(12)), S("XCVL", pack(1.f, 2, 3.f)), S("XCZA", pack(0xF12u)),
                            S("XCZC", pack(0xF13u)), S("XEZN", pack(0xF14u)), S("XFVC", pack(4.f)), S("XHTW", pack(5.f)), S("XIS2"),
                            S("XLCM", pack(2)), S("XLCN", pack(0xF15u)), S("XLIB", pack(0xF16u)), S("XLRT", pack(0xF17u, 0xF18u)),
                            S("XLTW", pack(0xF19u)), S("XMBP"), S("XMBR", pack(0xF1Au)), S("XNDP", pack(0xF1Bu, h16(44), h16(0))),
                            S("XOCP", pack(1.f, 2.f, 3.f, 4.f, 5.f, 6.f, 7.f, 8.f, 9.f)), S("XPRD", pack(6.f)), S("XPWR", pack(0xF1Cu, 1u)),
                            S("XRGB", pack(0.1f, 0.2f, 0.3f)), S("XRNK", pack(-1)), S("XSPC", pack(0xF1Du)), S("XTNM", pack(0xF1Eu)),
                            S("XWCN", pack(2u)), S("XWCU", pack(1.f, 0.5f)), S("XSCL", pack(0.75f)), S("XESP", pack(0xF1Fu, 1u)),
                            S("XLKR", pack(0xF20u, 0xF21u)), S("XLOC", pack(50u, 0xF22u, 0u, 0u, 0u)), S("DATA", at)}, 0x400),
        raw("ACHR", 0x211, {S("NAME", pack(0xF30u)), S("XAPD", pack(b8(2))), S("XAPR", pack(0xF31u, 1.5f)), S("XEZN", pack(0xF32u)),
                            S("XHOR", pack(0xF33u)), S("XIS2"), S("XLCM", pack(1)), S("XLCN", pack(0xF34u)), S("XLRT", pack(0xF35u)),
                            S("XOWN", pack(0xF36u)), S("XPRD", pack(7.f)), S("XRGB", pack(0.4f, 0.5f, 0.6f)), S("XSCL", pack(1.25f)),
                            S("XESP", pack(0xF37u, 2u)), S("XLKR", pack(0xF38u, 0xF39u)), S("DATA", at)}),
    });
    return cat({
        interior(0x2F0, {S("DATA", pack(h16(1))), S("LNAM", pack(0x1Fu)), S("XEZN", pack(0xF40u)), S("XILL", pack(0xF41u)),
                         S("XNAM", pack(b8(1))), S("XWEM", "Cubemaps\\Cave.dds"), S("XLCN", pack(0xF42u))}, refs),
        grp("STAT", 0x120, {S("OBND", bounds(1))}),
        grp("ACTI", 0x121, {S("OBND", bounds(2)), S("MODL", "Clutter\\Barrel.nif"), S("MODS", alt_tex("Wood", 0xE01, 2)),
                            S("DEST", pack(80, b8(2), b8(1), h16(0))),
                            S("DSTD", pack(b8(60), b8(0), b8(0), b8(1), 3, 0xE02u, 0xE03u, 4)), S("DMDL", "Clutter\\Cracked.nif"),
                            S("DMDS", alt_tex("Crack", 0xE04, 5)), S("DSTF"),
                            S("DMDL", "Clutter\\NotAStage.nif"),  // after DSTF: belongs to no stage
                            S("FNAM", pack(h16(4))), S("KNAM", pack(0xE05u)), S("KWDA", pack(0xE06u)), S("PNAM", pack(0x00112233u))}),
        grp("ARMO", 0x122, {S("OBND", bounds(3)), S("MO2S", alt_tex("Torso", 0xE11, 1)), S("MO4S", alt_tex("Hips", 0xE12, 2))}),
        grp("ARMA", 0x123, {S("MO2S", alt_tex("Male", 0xE13, 3)), S("MO3S", alt_tex("Female", 0xE14, 4)),
                            S("MO4S", alt_tex("Male1", 0xE15, 5)), S("MO5S", alt_tex("Female1", 0xE16, 6))}),
        grp("LVLI", 0x124, {S("OBND", bounds(4)), S("LVLD", pack(b8(0))), S("LVLO", pack(h16(1), h16(0), 0x121u, h16(1), h16(0))),
                            S("LVLO", pack(h16(2), h16(0), 0x122u, h16(1), h16(0))), S("COED", pack(0x125u, 0xE21u, 0.5f))}),
        grp("NPC_", 0x125, {S("OBND", bounds(5)), S("CNTO", pack(0x122u, 1)), S("COED", pack(0xE22u, 3u, 0.25f)),
                            S("DEST", pack(90, b8(1), b8(0), h16(0))), S("DSTD", pack(b8(30), b8(1), b8(0), b8(4), 0, 0u, 0u, 0))}),
        grp("FLOR", 0x126, {S("OBND", bounds(6)), S("FNAM", pack(h16(1))), S("PFPC", pack(b8(10), b8(20), b8(30), b8(40))),
                            S("PNAM", pack(5u)), S("SNAM", pack(0xE31u)), S("MODS", alt_tex("Leaf", 0xE32, 0))}),
        grp("FURN", 0x127, {S("OBND", bounds(7)), S("ENAM", pack(3u)), S("FNAM", pack(h16(2))), S("FNMK", pack(0xE41u)), S("KNAM", pack(0xE42u)),
                            S("MNAM", pack(0x40000001u)), S("NAM0", pack(h16(0), h16(8))), S("PNAM", pack(6u)),
                            S("XMRK", "Markers\\Chair.nif"), S("DEST", pack(70, b8(1), b8(0), h16(0))), S("MODS", alt_tex("Seat", 0xE43, 0))}),
        grp("IDLE", 0x128, {S("EDID", "IdleTest"), S("ANAM", pack(0xE51u, 0xE52u)), S("DATA", pack(b8(1), b8(2), b8(3), b8(4), h16(500))),
                            S("DNAM", "Actors\\0_Master.hkx"), S("ENAM", "IdleWave")}),
        grp("IDLM", 0x129, {S("OBND", bounds(8)), S("IDLF", pack(b8(5))), S("IDLC", pack(b8(2))), S("IDLT", pack(4.5f)),
                            S("IDLA", pack(0xE61u, 0xE62u)), S("MODS", alt_tex("Mark", 0xE63, 0))}),
        grp("LTEX", 0x12A, {S("HNAM", pack(b8(30), b8(31))), S("SNAM", pack(b8(32)))}),
        grp("MATT", 0x12B, {S("BNAM", pack(1.1f)), S("CNAM", pack(0.1f, 0.2f, 0.3f)), S("FNAM", pack(3u)), S("MNAM", "MaterialTest")}),
        grp("MSTT", 0x12C, {S("OBND", bounds(9)), S("DATA", pack(b8(1))), S("MODS", alt_tex("Move", 0xE71, 0)),
                            S("DEST", pack(60, b8(1), b8(0), h16(0)))}),
        grp("MUST", 0x12D, {S("BNAM", "Music\\Finale.xwm"), S("FNAM", pack(1.5f, 2.5f))}),
        grp("PACK", 0x12E, {S("IDLF", pack(b8(6))), S("IDLC", pack(b8(1))), S("IDLT", pack(8.f)), S("IDLA", pack(0xE81u)), S("XNAM", pack(b8(0))),
                            S("PFO2", pack(1u, 2u, h16(3), h16(4), b8(5), b8(0), b8(0), b8(0))), S("PFOR", pack(6u, 7u, h16(8), h16(9))), S("INAM", pack(0xE82u)), S("TNAM", pack(0xE83u)), S("TPIC", pack(0xE84u))}),
        grp("SNCT", 0x12F, {S("FULL", "Effects")}),
        grp("SNDR", 0x130, {S("CNAM", pack(0x1EEF540Au)), S("FNAM", "SoundFilter"), S("SNAM", pack(0xE91u))}),
        grp("SOPM", 0x131, {S("CNAM", pack(1u)), S("FNAM", pack(2u)), S("SNAM", pack(b8(3)))}),
        grp("TACT", 0x132, {S("OBND", bounds(10)), S("FNAM", pack(h16(9))), S("PNAM", pack(10u)), S("KWDA", pack(0xE92u))}),
        grp("TREE", 0x133, {S("OBND", bounds(11)), S("CNAM", pack(0.1f, 0.2f)), S("PFPC", pack(b8(1), b8(2), b8(3), b8(4))), S("SNAM", pack(0xE93u))}),
        grp("TXST", 0x134, {S("OBND", bounds(12)), S("DNAM", pack(h16(2))),
                            S("DODT", pack(1.f, 2.f, 3.f, 4.f, 5.f, 6.f, 7.f, b8(8), b8(9), h16(0), 0x00AABBCCu))}),
        grp("WATR", 0x135, {S("FULL", "Murky water"), S("DATA", pack(h16(15))), S("GNAM", pack(0xE94u, 0xE95u, 0u)), S("MNAM", "WaterMat")}),
        grp("WRLD", 0x136, {S("XEZN", pack(0xEA1u)), S("LTMP", pack(0xEA2u)), S("MNAM", pack(1024, 768, (s16)-5, (s16)6, (s16)7, (s16)-8)),
                            S("NAM0", pack(-100.f, -200.f)), S("NAM9", pack(100.f, 200.f)), S("NAMA", pack(1.75f)),
                            S("ONAM", pack(0.9f, 1.f, 2.f, 3.f)), S("TNAM", "Terrain\\Map.dds"), S("UNAM", "Terrain\\Hd.dds"),
                            S("WCTR", pack((s16)-3, (s16)4)), S("ZNAM", pack(0xEA3u))}),
        grp("WTHR", 0x137, {S("LNAM", pack(16u)), S("MODL", "Sky\\Aurora.nif"), S("TNAM", pack(0xEB1u))}),
        grp("DOOR", 0x138, {S("OBND", bounds(13)), S("MODS", alt_tex("Gate", 0xEC1, 0))}),
        grp("LIGH", 0x139, {S("OBND", bounds(14)), S("MODS", alt_tex("Lamp", 0xEC2, 0)), S("DEST", pack(20, b8(1), b8(0), h16(0)))}),
        grp("WEAP", 0x13A, {S("OBND", bounds(15)), S("MODS", alt_tex("Hilt", 0xEC3, 0))}),
        grp("AMMO", 0x13B, {S("OBND", bounds(16))}),
        grp("BOOK", 0x13C, {S("OBND", bounds(17)), S("MODS", alt_tex("Cover", 0xEC4, 0))}),
        grp("MISC", 0x13D, {S("OBND", bounds(18)), S("MODS", alt_tex("Skin", 0xEC5, 0))}),
        grp("KEYM", 0x13E, {S("OBND", bounds(19))}), grp("SLGM", 0x13F, {S("OBND", bounds(20))}),
        grp("SCRL", 0x140, {S("OBND", bounds(21))}), grp("ALCH", 0x141, {S("OBND", bounds(22)), S("MODS", alt_tex("Glass", 0xEC6, 0))}),
        grp("INGR", 0x142, {S("OBND", bounds(23)), S("MODS", alt_tex("Root", 0xEC7, 0))}), grp("CONT", 0x143, {S("OBND", bounds(24))}),
        grp("PROJ", 0x144, {S("OBND", bounds(25)), S("DEST", pack(11, b8(1), b8(0), h16(0)))}), grp("EXPL", 0x145, {S("OBND", bounds(26))}),
        grp("HAZD", 0x146, {S("OBND", bounds(27))}), grp("SPEL", 0x147, {S("OBND", bounds(28))}), grp("ENCH", 0x148, {S("OBND", bounds(29))}),
        grp("ADDN", 0x149, {S("OBND", bounds(30))}), grp("LVLN", 0x14A, {S("OBND", bounds(31))}), grp("LVSP", 0x14B, {S("OBND", bounds(32))}),
        grp("SOUN", 0x14C, {S("OBND", bounds(33))}), grp("ASPC", 0x14D, {S("OBND", bounds(34))}), grp("APPA", 0x14E, {S("OBND", bounds(35))}),
    });
}
#define PLCD_(id) row<OskRecPlcd>("PLCD", id)
#define REFL_(id) row<OskRecRefLoc>("REFL", id)
static OskRecDstrStage stage(u32 form_id, u32 i) { return item<OskRecDstrStage>("DSTR", row<OskRecDstr>("DSTR", form_id).stages, i); }
static bool alt_is(u32 form_id, const char (&slot)[5], const char *node, u32 txst, u32 index) {
    const OskRecList l = row<OskRecAltx>("ALTX", form_id).entries;
    for (u32 i = 0; i < l.count; i++) {
        const auto e = item<OskRecAltTex>("ALTX", l, i);
        if (e.slot == tag(slot)) return strx(e.node) == node && e.texture_set == txst && e.index == index && e.stage == 0;
    }
    return false;
}
static OskRecCoedEntry coed(u32 form_id) { return item<OskRecCoedEntry>("COED", row<OskRecCoed>("COED", form_id).entries, 0); }
#define OBND_(rec, id, n) T(rec, "OBND", row<OskRecObnd>("OBND", id).min[2] == -n && row<OskRecObnd>("OBND", id).max[0] == n)
#define SHOT_(rec, id, base_)                                                          \
    T(rec, "NAME", PLCD_(id).type == tag(rec) && PLCD_(id).base == base_),             \
    T(rec, "DATA", PLCD_(id).pos[1] == 20.f && PLCD_(id).rot[2] == 0.3f)
static const std::vector<Case> kPlaced = {
    SHOT_("PGRE", 0x200, 0xF01), SHOT_("PHZD", 0x201, 0xF04), SHOT_("PMIS", 0x202, 0xF07), SHOT_("PARW", 0x203, 0xF08),
    SHOT_("PBEA", 0x204, 0xF09), SHOT_("PFLA", 0x205, 0xF0A), SHOT_("PCON", 0x206, 0xF0B), SHOT_("PBAR", 0x207, 0xF0C),
    T("PGRE", "EDID", strx(PLCD_(0x200).edid) == "PgreRef"),
    T("PGRE", "VMAD", strx(PLCD_(0x200).script) == "TrapGrenade" &&
                      PLCD_(0x200).flags == (OSK_PLCD_HAS_SCRIPT | OSK_PLCD_PERSISTENT | OSK_PLCD_EP_OPPOSITE)),
    T("PGRE", "XOWN", PLCD_(0x200).owner == 0xF02),
    T("PGRE", "XESP", PLCD_(0x200).enable_parent == 0xF03 && (PLCD_(0x200).flags & OSK_PLCD_EP_OPPOSITE)),
    T("PGRE", "XSCL", PLCD_(0x200).scale == 1.5f),
    T("PHZD", "EDID", strx(PLCD_(0x201).edid) == "PhzdRef"),
    T("PHZD", "VMAD", strx(PLCD_(0x201).script) == "TrapHazard" &&
                      PLCD_(0x201).flags == (OSK_PLCD_HAS_SCRIPT | OSK_PLCD_DISABLED | OSK_PLCD_EP_POP_IN)),
    T("PHZD", "XOWN", PLCD_(0x201).owner == 0xF05),
    T("PHZD", "XESP", PLCD_(0x201).enable_parent == 0xF06 && (PLCD_(0x201).flags & OSK_PLCD_EP_POP_IN)),
    T("PHZD", "XSCL", PLCD_(0x201).scale == 2.5f && PLCD_(0x202).scale == 1.f),
    // where references are and what they hang on
    T("REFR", "NAME", REFL_(0x210).base == 0x120 && REFL_(0x210).cell == 0x2F0),
    T("REFR", "DATA", REFL_(0x210).pos[2] == 30.f && REFL_(0x210).rot[0] == 0.1f),
    T("REFR", "XSCL", REFL_(0x210).scale == 0.75f),
    T("REFR", "XESP", REFL_(0x210).enable_parent == 0xF1F && REFL_(0x210).enable_flags == 1),
    T("REFR", "XLCN", REFL_(0x210).location == 0xF15 && rs(0x210, "XLCN") == 0xF15),
    T("REFR", "XLKR", pair("REFL", REFL_(0x210).linked) == Pair{0xF20, 0xF21}),
    T("REFR", "XLOC", (REFL_(0x210).flags & 0x4000u) != 0),
    T("REFR", "VMAD", row<OskRecXapr>("XAPR", 0xF11).children.count == 1),
    T("REFR", "XAPR", triple("XAPR", row<OskRecXapr>("XAPR", 0xF11).children)[0] == 0x210 &&
                      triple("XAPR", row<OskRecXapr>("XAPR", 0xF11).children)[1] == 0x120 && rsf(0x210, "XAPR", 1) == 2.5f),
    T("REFR", "XACT", rs(0x210, "XACT") == 3),
    T("REFR", "XALP", rs(0x210, "XALP") == 7 && rs(0x210, "XALP", 1) == 9),
    T("REFR", "XAPD", rs(0x210, "XAPD") == 1 && (REFL_(0x210).flags & rec::kReflParentActivateOnly) &&
                      !(REFL_(0x211).flags & rec::kReflParentActivateOnly)),
    T("REFR", "XCNT", rs(0x210, "XCNT") == 12),
    T("REFR", "XCVL", rsf(0x210, "XCVL") == 1.f && rs(0x210, "XCVL", 1) == 2 && rsf(0x210, "XCVL", 2) == 3.f),
    T("REFR", "XCZA", rs(0x210, "XCZA") == 0xF12),
    T("REFR", "XCZC", rs(0x210, "XCZC") == 0xF13),
    T("REFR", "XEZN", rs(0x210, "XEZN") == 0xF14),
    T("REFR", "XFVC", rsf(0x210, "XFVC") == 4.f),
    T("REFR", "XHTW", rsf(0x210, "XHTW") == 5.f),
    T("REFR", "XIS2", rs(0x210, "XIS2") == 1),
    T("REFR", "XLCM", rs(0x210, "XLCM") == 2),
    T("REFR", "XLIB", rs(0x210, "XLIB") == 0xF16),
    T("REFR", "XLRT", rs(0x210, "XLRT") == 0xF17 && rs(0x210, "XLRT", 1) == 0xF18),
    T("REFR", "XLTW", rs(0x210, "XLTW") == 0xF19),
    T("REFR", "XMBP", rs(0x210, "XMBP") == 1),
    T("REFR", "XMBR", rs(0x210, "XMBR") == 0xF1A),
    T("REFR", "XNDP", rs(0x210, "XNDP") == 0xF1B && rs(0x210, "XNDP", 1) == 44),
    T("REFR", "XOCP", rsf(0x210, "XOCP", 8) == 9.f),
    T("REFR", "XPRD", rsf(0x210, "XPRD") == 6.f),
    T("REFR", "XPWR", rs(0x210, "XPWR") == 0xF1C),
    T("REFR", "XRGB", rsf(0x210, "XRGB", 2) == 0.3f),
    T("REFR", "XRNK", rs(0x210, "XRNK") == 0xFFFFFFFFu),
    T("REFR", "XSPC", rs(0x210, "XSPC") == 0xF1D),
    T("REFR", "XTNM", rs(0x210, "XTNM") == 0xF1E),
    T("REFR", "XWCN", rs(0x210, "XWCN") == 2),
    T("REFR", "XWCU", rsf(0x210, "XWCU", 1) == 0.5f),
    T("ACHR", "NAME", REFL_(0x211).base == 0xF30),
    T("ACHR", "DATA", REFL_(0x211).pos[0] == 10.f && REFL_(0x211).rot[1] == 0.2f),
    T("ACHR", "XSCL", REFL_(0x211).scale == 1.25f),
    T("ACHR", "XESP", REFL_(0x211).enable_parent == 0xF37 && REFL_(0x211).enable_flags == 2),
    T("ACHR", "XLCN", REFL_(0x211).location == 0xF34 && rs(0x211, "XLCN") == 0xF34),
    T("ACHR", "XLKR", pair("REFL", REFL_(0x211).linked) == Pair{0xF38, 0xF39}),
    T("ACHR", "XAPD", rs(0x211, "XAPD") == 2),
    T("ACHR", "XAPR", rs(0x211, "XAPR") == 0xF31 && rsf(0x211, "XAPR", 1) == 1.5f),
    T("ACHR", "XEZN", rs(0x211, "XEZN") == 0xF32),
    T("ACHR", "XHOR", rs(0x211, "XHOR") == 0xF33),
    T("ACHR", "XIS2", rs(0x211, "XIS2") == 1),
    T("ACHR", "XLCM", rs(0x211, "XLCM") == 1),
    T("ACHR", "XLRT", rs(0x211, "XLRT") == 0xF35),
    T("ACHR", "XOWN", rs(0x211, "XOWN") == 0xF36),
    T("ACHR", "XPRD", rsf(0x211, "XPRD") == 7.f),
    T("ACHR", "XRGB", rsf(0x211, "XRGB", 1) == 0.5f),
    T("CELL", "LNAM", rs(0x2F0, "LNAM") == 0x1F),
    T("CELL", "XEZN", rs(0x2F0, "XEZN") == 0xF40),
    T("CELL", "XILL", rs(0x2F0, "XILL") == 0xF41),
    T("CELL", "XNAM", rs(0x2F0, "XNAM") == 1),
    T("CELL", "XWEM", strx(rs(0x2F0, "XWEM")) == "textures/cubemaps/cave.dds"),
    // destruction, bounds, alternate textures, owners of contents
    T("ACTI", "DEST", row<OskRecDstr>("DSTR", 0x121).health == 80 && row<OskRecDstr>("DSTR", 0x121).vats_targetable == 1),
    T("ACTI", "DSTD", stage(0x121, 0).health_pct == 60 && stage(0x121, 0).flags == OSK_DSTS_CAP_DAMAGE && stage(0x121, 0).self_damage == 3 &&
                      stage(0x121, 0).explosion == 0xE02 && stage(0x121, 0).debris == 0xE03 && stage(0x121, 0).debris_count == 4),
    T("ACTI", "DMDL", strx(stage(0x121, 0).model) == "meshes/clutter/cracked.nif"),
    T("ACTI", "DSTF", strx(stage(0x121, 0).model) == "meshes/clutter/cracked.nif"),
    T("ACTI", "DMDL", dmdl(0x121, 0) && dmdl(0x121, 0)->model == "meshes/clutter/cracked.nif" && dmdl_count(0x121) == 1),  // not NotAStage
    T("ACTI", "DSTD", dmdl(0x121, 0) && dmdl(0x121, 0)->index == 0 && dmdl(0x121, 0)->flags == 1 && dmdl(0x121, 0)->damage_stage == 0),
    T("ACTI", "DEST", dmdl_count(0x121) == 1),
    T("ACTI", "DMDS", alt_is(0x121, "DMDS", "Crack", 0xE04, 5)),
    T("NPC_", "DEST", row<OskRecDstr>("DSTR", 0x125).health == 90),
    T("NPC_", "DSTD", stage(0x125, 0).health_pct == 30 && stage(0x125, 0).index == 1 && stage(0x125, 0).flags == OSK_DSTS_DESTROY),
    T("FURN", "DEST", row<OskRecDstr>("DSTR", 0x127).health == 70),
    T("MSTT", "DEST", row<OskRecDstr>("DSTR", 0x12C).health == 60),
    T("LIGH", "DEST", row<OskRecDstr>("DSTR", 0x139).health == 20),
    T("PROJ", "DEST", row<OskRecDstr>("DSTR", 0x144).health == 11),
    T("ACTI", "MODS", alt_is(0x121, "MODS", "Wood", 0xE01, 2)),
    T("ARMO", "MO2S", alt_is(0x122, "MO2S", "Torso", 0xE11, 1)),
    T("ARMO", "MO4S", alt_is(0x122, "MO4S", "Hips", 0xE12, 2)),
    T("ARMA", "MO2S", alt_is(0x123, "MO2S", "Male", 0xE13, 3)),
    T("ARMA", "MO3S", alt_is(0x123, "MO3S", "Female", 0xE14, 4)),
    T("ARMA", "MO4S", alt_is(0x123, "MO4S", "Male1", 0xE15, 5)),
    T("ARMA", "MO5S", alt_is(0x123, "MO5S", "Female1", 0xE16, 6)),
    T("FLOR", "MODS", alt_is(0x126, "MODS", "Leaf", 0xE32, 0)),
    T("FURN", "MODS", alt_is(0x127, "MODS", "Seat", 0xE43, 0)),
    T("IDLM", "MODS", alt_is(0x129, "MODS", "Mark", 0xE63, 0)),
    T("MSTT", "MODS", alt_is(0x12C, "MODS", "Move", 0xE71, 0)),
    T("DOOR", "MODS", alt_is(0x138, "MODS", "Gate", 0xEC1, 0)),
    T("LIGH", "MODS", alt_is(0x139, "MODS", "Lamp", 0xEC2, 0)),
    T("WEAP", "MODS", alt_is(0x13A, "MODS", "Hilt", 0xEC3, 0)),
    T("BOOK", "MODS", alt_is(0x13C, "MODS", "Cover", 0xEC4, 0)),
    T("MISC", "MODS", alt_is(0x13D, "MODS", "Skin", 0xEC5, 0)),
    T("ALCH", "MODS", alt_is(0x141, "MODS", "Glass", 0xEC6, 0)),
    T("INGR", "MODS", alt_is(0x142, "MODS", "Root", 0xEC7, 0)),
    T("LVLI", "COED", coed(0x124).index == 1 && coed(0x124).owner == 0x125 && coed(0x124).global_or_rank == 0xE21 && coed(0x124).condition == 0.5f),
    T("NPC_", "COED", coed(0x125).index == 0 && coed(0x125).owner == 0xE22 && coed(0x125).global_or_rank == 3 && coed(0x125).condition == 0.25f),
    OBND_("STAT", 0x120, 1), OBND_("ACTI", 0x121, 2), OBND_("ARMO", 0x122, 3), OBND_("LVLI", 0x124, 4), OBND_("NPC_", 0x125, 5),
    OBND_("FLOR", 0x126, 6), OBND_("FURN", 0x127, 7), OBND_("IDLM", 0x129, 8), OBND_("MSTT", 0x12C, 9), OBND_("TACT", 0x132, 10),
    OBND_("TREE", 0x133, 11), OBND_("TXST", 0x134, 12), OBND_("DOOR", 0x138, 13), OBND_("LIGH", 0x139, 14), OBND_("WEAP", 0x13A, 15),
    OBND_("AMMO", 0x13B, 16), OBND_("BOOK", 0x13C, 17), OBND_("MISC", 0x13D, 18), OBND_("KEYM", 0x13E, 19), OBND_("SLGM", 0x13F, 20),
    OBND_("SCRL", 0x140, 21), OBND_("ALCH", 0x141, 22), OBND_("INGR", 0x142, 23), OBND_("CONT", 0x143, 24), OBND_("PROJ", 0x144, 25),
    OBND_("EXPL", 0x145, 26), OBND_("HAZD", 0x146, 27), OBND_("SPEL", 0x147, 28), OBND_("ENCH", 0x148, 29), OBND_("ADDN", 0x149, 30),
    OBND_("LVLN", 0x14A, 31), OBND_("LVSP", 0x14B, 32), OBND_("SOUN", 0x14C, 33), OBND_("ASPC", 0x14D, 34), OBND_("APPA", 0x14E, 35),
    // the scalar fields of base forms
    T("ACTI", "FNAM", fs(0x121, "FNAM") == 4),
    T("ACTI", "KNAM", fs(0x121, "KNAM") == 0xE05),
    T("ACTI", "KWDA", fs(0x121, "KWDA") == 0xE06),
    T("ACTI", "PNAM", fs(0x121, "PNAM") == 0x00112233),
    T("FLOR", "FNAM", fs(0x126, "FNAM") == 1),
    T("FLOR", "PFPC", fs(0x126, "PFPC") == 10 && fs(0x126, "PFPC", 3) == 40),
    T("FLOR", "PNAM", fs(0x126, "PNAM") == 5),
    T("FLOR", "SNAM", fs(0x126, "SNAM") == 0xE31),
    T("FURN", "ENAM", fs(0x127, "ENAM") == 3),
    T("FURN", "FNAM", fs(0x127, "FNAM") == 2),
    T("FURN", "FNMK", fs(0x127, "FNMK") == 0xE41),
    T("FURN", "KNAM", fs(0x127, "KNAM") == 0xE42),
    T("FURN", "MNAM", fs(0x127, "MNAM") == 0x40000001),
    T("FURN", "NAM0", fs(0x127, "NAM0", 1) == 8),
    T("FURN", "PNAM", fs(0x127, "PNAM") == 6),
    T("FURN", "XMRK", fss(0x127, "XMRK") == "meshes/markers/chair.nif"),
    T("IDLE", "EDID", fss(0x128, "EDID") == "IdleTest"),
    T("IDLE", "ANAM", fs(0x128, "ANAM") == 0xE51 && fs(0x128, "ANAM", 1) == 0xE52),
    T("IDLE", "DATA", fs(0x128, "DATA", 2) == 3 && fs(0x128, "DATA", 4) == 500),
    T("IDLE", "DNAM", fss(0x128, "DNAM") == "Actors\\0_Master.hkx"),
    T("IDLE", "ENAM", fss(0x128, "ENAM") == "IdleWave"),
    T("IDLM", "IDLF", fs(0x129, "IDLF") == 5),
    T("IDLM", "IDLC", fs(0x129, "IDLC") == 2),
    T("IDLM", "IDLT", fsf(0x129, "IDLT") == 4.5f),
    T("IDLM", "IDLA", fs(0x129, "IDLA") == 0xE61 && fs(0x129, "IDLA", 1) == 0xE62),
    T("LTEX", "HNAM", fs(0x12A, "HNAM") == 30 && fs(0x12A, "HNAM", 1) == 31),
    T("LTEX", "SNAM", fs(0x12A, "SNAM") == 32),
    T("MATT", "BNAM", fsf(0x12B, "BNAM") == 1.1f),
    T("MATT", "CNAM", fsf(0x12B, "CNAM", 2) == 0.3f),
    T("MATT", "FNAM", fs(0x12B, "FNAM") == 3),
    T("MATT", "MNAM", fss(0x12B, "MNAM") == "MaterialTest"),
    T("MSTT", "DATA", fs(0x12C, "DATA") == 1),
    T("MUST", "BNAM", fss(0x12D, "BNAM") == "Music\\Finale.xwm"),
    T("MUST", "FNAM", fsf(0x12D, "FNAM") == 1.5f && fsf(0x12D, "FNAM", 1) == 2.5f),
    T("PACK", "IDLF", fs(0x12E, "IDLF") == 6),
    T("PACK", "IDLC", fs(0x12E, "IDLC") == 1),
    T("PACK", "IDLT", fsf(0x12E, "IDLT") == 8.f),
    T("PACK", "IDLA", fs(0x12E, "IDLA") == 0xE81),
    T("PACK", "PFO2", fs(0x12E, "PFO2", 1) == 2 && fs(0x12E, "PFO2", 3) == 4 && fs(0x12E, "PFO2", 4) == 5),
    T("PACK", "PFOR", fs(0x12E, "PFOR") == 6 && fs(0x12E, "PFOR", 3) == 9),
    T("PACK", "INAM", fs(0x12E, "INAM") == 0xE82),
    T("PACK", "TNAM", fs(0x12E, "TNAM") == 0xE83),
    T("PACK", "TPIC", fs(0x12E, "TPIC") == 0xE84),
    T("SNCT", "FULL", fss(0x12F, "FULL") == "Effects"),
    T("SNDR", "CNAM", fs(0x130, "CNAM") == 0x1EEF540A),
    T("SNDR", "FNAM", fss(0x130, "FNAM") == "SoundFilter"),
    T("SNDR", "SNAM", fs(0x130, "SNAM") == 0xE91),
    T("SOPM", "CNAM", fs(0x131, "CNAM") == 1),
    T("SOPM", "FNAM", fs(0x131, "FNAM") == 2),
    T("SOPM", "SNAM", fs(0x131, "SNAM") == 3),
    T("TACT", "FNAM", fs(0x132, "FNAM") == 9),
    T("TACT", "KWDA", fs(0x132, "KWDA") == 0xE92),
    T("TACT", "PNAM", fs(0x132, "PNAM") == 10),
    T("TREE", "CNAM", fsf(0x133, "CNAM") == 0.1f && fsf(0x133, "CNAM", 1) == 0.2f),
    T("TREE", "PFPC", fs(0x133, "PFPC", 2) == 3),
    T("TREE", "SNAM", fs(0x133, "SNAM") == 0xE93),
    T("TXST", "DNAM", fs(0x134, "DNAM") == 2),
    T("TXST", "DODT", fsf(0x134, "DODT", 6) == 7.f && fs(0x134, "DODT", 8) == 9 && fs(0x134, "DODT", 9) == 0x00AABBCC),
    T("WATR", "FULL", fss(0x135, "FULL") == "Murky water"),
    T("WATR", "DATA", fs(0x135, "DATA") == 15),
    T("WATR", "GNAM", fs(0x135, "GNAM") == 0xE94 && fs(0x135, "GNAM", 1) == 0xE95),
    T("WATR", "MNAM", fss(0x135, "MNAM") == "WaterMat"),
    T("WRLD", "XEZN", fs(0x136, "XEZN") == 0xEA1),
    T("WRLD", "LTMP", fs(0x136, "LTMP") == 0xEA2),
    T("WRLD", "MNAM", fs(0x136, "MNAM") == 1024 && fs(0x136, "MNAM", 2) == (u32)-5 && fs(0x136, "MNAM", 5) == (u32)-8),
    T("WRLD", "NAM0", fsf(0x136, "NAM0", 1) == -200.f),
    T("WRLD", "NAM9", fsf(0x136, "NAM9") == 100.f),
    T("WRLD", "NAMA", fsf(0x136, "NAMA") == 1.75f),
    T("WRLD", "ONAM", fsf(0x136, "ONAM") == 0.9f && fsf(0x136, "ONAM", 3) == 3.f),
    T("WRLD", "TNAM", fss(0x136, "TNAM") == "textures/terrain/map.dds"),
    T("WRLD", "UNAM", fss(0x136, "UNAM") == "textures/terrain/hd.dds"),
    T("WRLD", "WCTR", fs(0x136, "WCTR") == (u32)-3 && fs(0x136, "WCTR", 1) == 4),
    T("WRLD", "ZNAM", fs(0x136, "ZNAM") == 0xEA3),
    T("WTHR", "LNAM", fs(0x137, "LNAM") == 16),
    T("WTHR", "MODL", fss(0x137, "MODL") == "meshes/sky/aurora.nif"),
    T("WTHR", "TNAM", fs(0x137, "TNAM") == 0xEB1),
};

// ---- packages, idles, activatable bases and the references packages use ----
static bool convert_ai_tables(const esm::LoadOrder &lo) {
    ai::Result res;
    std::string err;
    if (!ai::convert_ai(lo, res, &err)) return false;
    t_tables = std::move(res.payloads);
    return true;
}
static Bytes ai_plugin() {
    const Bytes at = pack(100.f, 200.f, 300.f, 0.f, 0.f, 1.5f), at2 = pack(-7.f, 8.f, 9.f, 0.f, 0.f, 0.5f);
    return cat({
        // the package holds the values, its template the procedure tree and the names
        grp("PACK", 0x100, {S("VMAD", vmad("Fragment_P")), S("PKDT", pack(0x08000010u, b8(18), b8(0), b8(2), b8(0), 0u)),
                            S("PSDT", pack(b8(3), b8(4), b8(5), b8(6), b8(7), b8(0), h16(0), 240)), S("CTDA", ctda(1.f)), S("CIS1", "first"),
                            S("CTDA", ctda(2.f)), S("CIS2", "second"), S("QNAM", pack(0x110u)), S("PKCU", pack(5u, 0x101u, 1u)),
                            S("ANAM", "Location"), S("PLDT", pack(0u, 0x301u, 512)), S("ANAM", "TargetSelector"), S("PTDA", pack(0u, 0x302u, 9)),
                            S("ANAM", "Topic"), S("PDTO", pack(0u, 0xD01u)), S("ANAM", "Bool"), S("CNAM", pack(b8(1))),
                            S("UNAM", pack(b8(5))), S("UNAM", pack(b8(7))), S("UNAM", pack(b8(9))), S("UNAM", pack(b8(11))), S("XNAM", pack(b8(2)))}),
        grp("PACK", 0x101, {S("PKDT", pack(0u, b8(19), b8(0), b8(0), b8(0), 0u)), S("XNAM", pack(b8(0))), S("ANAM", "Sequence"), S("PRCB", pack(1u, 0u)),
                            S("ANAM", "Procedure"), S("CTDA", ctda(3.f)), S("PNAM", "Travel"), S("FNAM", pack(1u)),
                            S("PKC2", pack(b8(5))), S("PKC2", pack(b8(7))), S("PKC2", pack(b8(9))), S("PKC2", pack(b8(11))),
                            S("UNAM", pack(b8(11))), S("BNAM", "Ride Horse if Possible?")}),
        grp("QUST", 0x110, {S("ALST", pack(2u)), S("ALFR", pack(0x303u)), S("ALPC", pack(0x100u)), S("ALFC", pack(0xD11u)), S("ALFI", pack(6)), S("ALED")}),
        grp("SCEN", 0x111, {S("ANAM", pack(h16(3))), S("INAM", pack(4u)), S("PNAM", pack(0x100u)), S("ANAM")}),
        grp("SMQN", 0x112, {S("NNAM", pack(0x110u)), S("RNAM", pack(48.f))}),
        grp("IDLE", 0x113, {S("ENAM", "IdleWave")}),
        grp("IDLM", 0x114, {S("IDLT", pack(12.5f))}),
        grp("FURN", 0x115, {S("FULL", "Chair")}),
        grp("ACTI", 0x116, {S("VMAD", vmad("Lever")), S("FULL", "Lever"), S("RNAM", "Pull"), S("DEST", pack(40, b8(1), b8(0), h16(0))),
                            S("DSTD", pack(b8(50), b8(1), b8(2), b8(4), 6, 0u, 0u, 0))}),
        grp("ACTI", 0x11B, {S("FULL", "Plain box")}),
        grp("TACT", 0x117, {S("FULL", "Statue"), S("VNAM", pack(0xD21u))}),
        grp("RACE", 0x118, {S("EDID", "HorseRace"), S("KWDA", pack(0xD31u, 0xD32u))}),
        grp("FLST", 0x119, {S("LNAM", pack(0x101u))}),
        grp("NPC_", 0x11A, {S("RNAM", pack(0x118u)), S("PKID", pack(0x100u)), S("DPLT", pack(0x119u))}),
        interior(0x2F0, {S("DATA", pack(h16(1)))}, cat({
            raw("REFR", 0x301, {S("NAME", pack(0x114u)), S("XLKR", pack(0xD41u, 0x302u)), S("DATA", at)}, 0x400),
            raw("REFR", 0x302, {S("NAME", pack(0x115u)), S("DATA", at2)}, 0x800),
            raw("REFR", 0x303, {S("NAME", pack(0x120u)), S("XPRM", pack(10.f, 20.f, 30.f, 0.f, 0.f, 0.f, 0.f, 2u)), S("DATA", at)}),
            raw("REFR", 0x304, {S("VMAD", vmad("Trigger")), S("NAME", pack(0x120u)), S("XPRM", pack(1.f, 2.f, 4.f, 0.f, 0.f, 0.f, 0.f, 1u)),
                                S("XSCL", pack(3.f)), S("XESP", pack(0xD51u, 1u)), S("DATA", at)}),
            raw("REFR", 0x305, {S("NAME", pack(0x121u)), S("XTEL", pack(0x306u, 1.f, 2.f, 3.f, 0.f, 0.f, 0.25f, 1u)), S("XLOC", pack(1u, 0u)), S("DATA", at)}),
            raw("REFR", 0x306, {S("NAME", pack(0x121u)), S("XTEL", pack(0x305u, 4.f, 5.f, 6.f, 0.f, 0.f, 0.f, 0u)), S("DATA", at2)}),
            raw("REFR", 0x307, {S("NAME", pack(0x120u)), S("DATA", at)}),
            raw("REFR", 0x309, {S("NAME", pack(0x116u)), S("XPRM", pack(5.f, 5.f, 5.f, 0.f, 0.f, 0.f, 0.f, 1u)), S("XTRI", pack(15u)), S("DATA", at)}),
            raw("REFR", 0x30A, {S("NAME", pack(0x11Bu)), S("XPRM", pack(6.f, 7.f, 8.f, 0.f, 0.f, 0.f, 0.f, 1u)), S("DATA", at)}),
            raw("REFR", 0x30B, {S("NAME", pack(0x21u)), S("XPRM", pack(9.f, 7.f, 8.f, 0.f, 0.f, 0.f, 0.f, 1u)), S("XTRI", pack(49u)), S("DATA", at)}),
            raw("ACHR", 0x308, {S("NAME", pack(0x11Au)), S("XLKR", pack(0x307u)), S("DATA", at2)}),
        })),
    });
}
#define PKAI_ row<OskRecPkai>("PKAI", 0x100)
static OskRecPkaiLeaf leaf() { return item<OskRecPkaiLeaf>("PKAI", PKAI_.leaves, 0); }
static OskRecPkaiInput input(u32 i) { return item<OskRecPkaiInput>("PKAI", PKAI_.inputs, i); }
static OskRecCond aicn(OskRecCondRef c, u32 i = 0) {
    const u8 *p = table("AICN");
    OskRecCond o{};
    if (p && i < c.count) std::memcpy(&o, p + ((const OskRecTableHeader *)p)->rows_offset + (c.first + i) * sizeof o, sizeof o);
    return o;
}
static std::string aist(u32 off) { return pool("AIST", off & ~OSK_AI_STR); }
#define TRIG_ row<OskRecTrig>("TRIG", 0x304)
#define AREF_(id) row<OskRecAiRef>("AREF", id)
static const std::vector<Case> kAi = {
    T("PACK", "VMAD", (PKAI_.flags & OSK_PKAI_F_HAS_FRAGMENTS) != 0),
    T("PACK", "PKDT", PKAI_.pkdt_flags == 0x08000010 && PKAI_.type == 18 && PKAI_.speed == 2 && (PKAI_.flags & OSK_PKAI_F_UNARMED)),
    T("PACK", "PSDT", PKAI_.month == 3 && PKAI_.day_of_week == 4 && PKAI_.date == 5 && PKAI_.hour == 6 && PKAI_.minute == 7 && PKAI_.duration == 240),
    T("PACK", "CTDA", aicn(PKAI_.cond).value.f == 1.f && aicn(leaf().cond).value.f == 3.f),
    T("PACK", "CIS1", aist(aicn(PKAI_.cond, 0).str) == "first"),
    T("PACK", "CIS2", aist(aicn(PKAI_.cond, 1).str) == "second"),
    T("PACK", "QNAM", PKAI_.quest == 0x110 && (PKAI_.flags & OSK_PKAI_F_QUEST)),
    T("PACK", "PKCU", PKAI_.root_template == 0x101 && (PKAI_.flags & OSK_PKAI_F_TEMPLATE)),
    T("PACK", "XNAM", PKAI_.leaves.count == 1),
    T("PACK", "ANAM", leaf().branch == OSK_AIBR_SEQUENCE && input(0).kind == OSK_AIIN_LOCATION && input(1).kind == OSK_AIIN_TARGET_SELECTOR &&
                      input(2).kind == OSK_AIIN_TOPIC && input(3).kind == OSK_AIIN_BOOL),
    T("PACK", "PRCB", leaf().depth == 2 && leaf().branch == OSK_AIBR_SEQUENCE),
    T("PACK", "PNAM", leaf().proc == OSK_AIPROC_TRAVEL && PKAI_.proc == OSK_AIPROC_TRAVEL),
    T("PACK", "FNAM", leaf().flags == OSK_AILEAF_F_SUCCESS_COMPLETES),
    T("PACK", "PKC2", leaf().input_count == 4 && input(3).index == 11),
    T("PACK", "UNAM", input(0).index == 5 && input(0).kind == OSK_AIIN_LOCATION && input(1).index == 7 && input(1).kind == OSK_AIIN_TARGET_SELECTOR),
    T("PACK", "BNAM", (PKAI_.flags & OSK_PKAI_F_RIDE_HORSE) != 0),
    T("PACK", "PLDT", input(0).a == 0x301 && input(0).b == 512),
    T("PACK", "PTDA", input(1).a == 0x302 && input(1).b == 9),
    T("PACK", "PDTO", input(2).a == 0xD01),
    T("PACK", "CNAM", input(3).a == 1),
    T("QUST", "ALPC", pair("QAPK", row<OskRecList>("QAPK", 0x110)) == Pair{2, 0x100}),
    T("QUST", "ALFC", pair("QAFC", row<OskRecList>("QAFC", 0x110)) == Pair{2, 0xD11}),
    T("QUST", "ALFI", pair("QAFI", row<OskRecList>("QAFI", 0x110)) == Pair{2, 6}),
    T("QUST", "ALFR", row<OskRecTrig>("TRIG", 0x303).base == 0x120 && row<OskRecTrig>("TRIG", 0x303).flags >> 16 == OSK_TRIG_SPHERE),
    T("QUST", "ALST", pair("QAPK", row<OskRecList>("QAPK", 0x110))[0] == 2),
    T("SCEN", "ANAM", row<OskRecList>("SCAP", 0x111).count == 1),
    T("SCEN", "INAM", pair("SCAP", row<OskRecList>("SCAP", 0x111))[0] == 4),
    T("SCEN", "PNAM", pair("SCAP", row<OskRecList>("SCAP", 0x111))[1] == 0x100),
    T("SMQN", "RNAM", row<f32>("SMHR", 0x110) == 2.f),
    T("SMQN", "NNAM", row<f32>("SMHR", 0x110) == 2.f),
    T("IDLE", "ENAM", row<Pair>("IDLC", 0x113)[0] == (u32)osk_path_key("meshes/actors/character/animations/Wave.hkx")),
    T("IDLM", "IDLT", AREF_(0x301).param == 12.5f && (AREF_(0x301).flags & OSK_AREF_F_IDLE_MARKER)),
    T("FURN", "FULL", aist(row<OskRecActv>("ACTV", 0x115).name) == "Chair" && row<OskRecActv>("ACTV", 0x115).kind == tag("FURN")),
    T("ACTI", "VMAD", row<OskRecTrig>("TRIG", 0x309).flags == (OSK_TRIG_F_BASE_SCRIPT | (u32)OSK_TRIG_BOX << 16)),
    T("ACTI", "FULL", aist(row<OskRecActv>("ACTV", 0x116).name) == "Lever"),
    T("ACTI", "RNAM", aist(row<OskRecActv>("ACTV", 0x116).verb) == "Pull"),
    T("ACTI", "DEST", row<OskRecDest>("DEST", 0x116).health == 40),
    T("ACTI", "DSTD", row<OskRecDest>("DEST", 0x116).n == 1 && row<OskRecDest>("DEST", 0x116).stage[0].pct == 50 &&
                      row<OskRecDest>("DEST", 0x116).stage[0].index == 2 && row<OskRecDest>("DEST", 0x116).stage[0].flags == OSK_DESTF_DESTROY &&
                      row<OskRecDest>("DEST", 0x116).stage[0].dps == 6),
    T("TACT", "FULL", aist(row<OskRecActv>("ACTV", 0x117).name) == "Statue"),
    T("TACT", "VNAM", row<OskRecActv>("ACTV", 0x117).voice == 0xD21),
    T("RACE", "EDID", row<u32>("HRSE", 0x11A) == 0x118),
    T("RACE", "KWDA", form("RAKW", row<OskRecList>("RAKW", 0x118), 1) == 0xD32),
    T("NPC_", "RNAM", row<u32>("HRSE", 0x11A) == 0x118),
    T("NPC_", "PKID", form("NPKG", row<OskRecList>("NPKG", 0x11A), 0) == 0x100),
    T("NPC_", "DPLT", form("NPKG", row<OskRecList>("NPKG", 0x11A), 1) == 0x101),
    T("FLST", "LNAM", form("NPKG", row<OskRecList>("NPKG", 0x11A), 1) == 0x101),
    T("REFR", "VMAD", TRIG_.flags == (OSK_TRIG_F_REF_SCRIPT | OSK_TRIG_F_WALKED_INTO | (u32)OSK_TRIG_BOX << 16)),
    // layer 15 is a thing to use (0x309 above has no WALKED_INTO), any other or none a volume one walks into
    T("REFR", "XTRI", !(row<OskRecTrig>("TRIG", 0x309).flags & OSK_TRIG_F_WALKED_INTO) && row<OskRecTrig>("TRIG", 0x30A).flags & OSK_TRIG_F_WALKED_INTO &&
                      row<OskRecTrig>("NCUT", 0x30B).half[0] == 9.f && !row<OskRecTrig>("TRIG", 0x30B).base), // layer 49 cuts people's ways
    // a volume of an activator without any script is there too, and says so
    T("REFR", "XPRM", TRIG_.half[2] == 12.f && row<OskRecTrig>("TRIG", 0x30A).half[1] == 7.f &&
                      row<OskRecTrig>("TRIG", 0x30A).flags == (OSK_TRIG_F_WALKED_INTO | (u32)OSK_TRIG_BOX << 16)),
    T("REFR", "XSCL", TRIG_.half[0] == 3.f),
    T("REFR", "XESP", TRIG_.enable_parent == 0xD51 && TRIG_.enable_flags == 1),
    T("REFR", "NAME", AREF_(0x302).base == 0x115 && AREF_(0x302).flags == (OSK_AREF_F_FURNITURE | OSK_AREF_F_INITIALLY_DISABLED)),
    T("REFR", "DATA", AREF_(0x302).pos[0] == -7.f && AREF_(0x302).rot_z == 0.5f && TRIG_.pos[1] == 200.f),
    T("REFR", "XLKR", pair("AREF", AREF_(0x301).linked) == Pair{0xD41, 0x302}),
    T("REFR", "XTEL", row<OskRecDoor>("DOOR", 0x305).dest_door == 0x306 && row<OskRecDoor>("DOOR", 0x305).dest_cell == 0x2F0 &&
                      row<OskRecDoor>("DOOR", 0x305).dest_pos[1] == 2.f && row<OskRecDoor>("DOOR", 0x305).dest_rot_z == 0.25f &&
                      (row<OskRecDoor>("DOOR", 0x305).flags & 0xFF) == 1),
    T("REFR", "XLOC", (row<OskRecDoor>("DOOR", 0x305).flags & 0x100) != 0),
    T("ACHR", "XLKR", AREF_(0x307).base == 0x120),
};

// ---- what the menus show ----
static bool convert_ui_tables(const esm::LoadOrder &lo) {
    uirec::Result res;
    oska::BsaSet none;
    uirec::build(lo, nullptr, none, res);
    t_tables.clear();
    for (auto &t : res.tables) {
        world::Payload p{};
        p.key = rec::table_key(t.type);
        p.bytes = std::move(t.bytes);
        t_tables.push_back(std::move(p));
    }
    return true;
}
static std::string stru(u32 off) { return pool("STRU", off); }
static Bytes ui_plugin() {
    return cat({
        grp("MGEF", 0x10, {S("DNAM", "Burns for <mag> points")}),
        grp("PERK", 0x11, {S("FULL", "Armsman"), S("DESC", "Hit harder"), S("CTDA", ctda(20.f)), S("DATA", pack(b8(0), b8(30), b8(5), b8(1), b8(1))),
                           S("NNAM", pack(0xA01u)), S("PRKE", pack(b8(2), b8(0), b8(0))), S("CTDA", ctda(99.f)), S("PRKF")}),
        grp("AVIF", 0x12, {S("FULL", "One-handed"), S("DESC", "Swords"), S("PNAM", pack(0x11u)), S("XNAM", pack(2u)), S("YNAM", pack(3u)),
                           S("HNAM", pack(0.25f)), S("VNAM", pack(0.5f)), S("CNAM", pack(8u)), S("INAM", pack(7u))}),
        grp("COBJ", 0x13, {S("CNTO", pack(0xA11u, 3)), S("CTDA", ctda(21.f)), S("CNAM", pack(0xA12u)), S("BNAM", pack(0xA13u)), S("NAM1", pack(h16(2)))}),
        grp("STAT", 0x14, {S("MODL", "LoadScreenArt\\Dragon.nif")}),
        grp("LSCR", 0x15, {S("DESC", "Dragons are back"), S("CTDA", ctda(22.f)), S("NNAM", pack(0x14u)), S("SNAM", pack(1.5f)),
                           S("RNAM", pack((s16)10, (s16)20, (s16)30)), S("ONAM", pack((s16)-40, (s16)50)), S("XNAM", pack(1.f, 2.f, 3.f))}),
        grp("MESG", 0x16, {S("DESC", "Really?"), S("FULL", "Confirm"), S("DNAM", pack(1u)), S("ITXT", "Yes")}),
        grp("DOOR", 0x18, {S("FULL", "Gate")}),
        grp("FURN", 0x19, {S("FULL", "Forge"), S("KWDA", pack(0xA13u)), S("WBDT", pack(b8(1), b8(10))), S("FNPR", pack(h16(2), h16(1)))}),
        grp("FLOR", 0x1A, {S("FULL", "Nirnroot"), S("RNAM", "Pick"), S("PFIG", pack(0xA21u))}),
        grp("TREE", 0x1B, {S("FULL", "Bush"), S("PFIG", pack(0xA22u))}),
        grp("FACT", 0x1C, {S("DATA", pack(0x4000u)), S("VEND", pack(0xA31u)), S("VENC", pack(0x301u)),
                           S("VENV", pack(h16(8), h16(20), h16(0), h16(0), b8(1), b8(1), h16(0)))}),
        grp("BOOK", 0x1D, {S("INAM", pack(0x1Eu)), S("YNAM", pack(0xA41u)), S("ZNAM", pack(0xA42u))}),
        grp("STAT", 0x1E, {S("MODL", "Clutter\\Books\\Note01.nif")}),
        grp("QUST", 0x1F, {S("ALST", pack(3u)), S("CNTO", pack(0xA51u, 4)), S("ALED")}),
        grp("WRLD", 0x20, {S("FULL", "Testland")}),
#define SND_(type, id, up, down) grp(type, id, {S("YNAM", pack(up)), S("ZNAM", pack(down))})
        SND_("WEAP", 0x21, 0xA61u, 0xA62u), SND_("ARMO", 0x22, 0xA63u, 0xA64u), SND_("AMMO", 0x23, 0xA65u, 0xA66u), SND_("ALCH", 0x24, 0xA67u, 0xA68u),
        SND_("INGR", 0x25, 0xA69u, 0xA6Au), SND_("MISC", 0x26, 0xA6Bu, 0xA6Cu), SND_("KEYM", 0x27, 0xA6Du, 0xA6Eu),
        SND_("SLGM", 0x28, 0xA6Fu, 0xA70u), SND_("SCRL", 0x29, 0xA71u, 0xA72u),
        interior(0x2F0, {S("DATA", pack(h16(1))), S("FULL", "Cellar"), S("XOWN", pack(0xA81u))},
                 raw("REFR", 0x301, {S("NAME", pack(0xA82u)), S("XOWN", pack(0xA83u)), S("XLOC", pack(75u, 0xA84u, 0u, 0u, 0u)), S("DATA", Bytes(24, 0))})),
    });
}
#define UPERK_ row<OskRecPerk>("PERK", 0x11)
#define NODE_ item<std::array<u32, 6>>("PTRE", row<OskRecTree>("PTRE", 0x12).nodes, 0)
#define UCOBJ_ row<OskRecCobj>("COBJ", 0x13)
#define ULSCR_ row<OskRecLscr>("LSCR", 0x15)
#define UMESG_ row<OskRecMesg>("MESG", 0x16)
#define UVEND_ row<OskRecVend>("VEND", 0x1C)
static f32 raw_cond(const char (&t)[5], OskRecList l) { return as_f(item<std::array<u32, OSK_REC_COND_U32>>(t, l, 0)[1]); }
#define USND_(rec, id, up_, down_)                          \
    T(rec, "YNAM", row<OskRecUsnd>("USND", id).up == up_), \
    T(rec, "ZNAM", row<OskRecUsnd>("USND", id).down == down_)
static const std::vector<Case> kUi = {
    T("MGEF", "DNAM", stru(row<OskRecMgtx>("MGTX", 0x10).desc) == "Burns for <mag> points"),
    T("PERK", "FULL", stru(UPERK_.name) == "Armsman"),
    T("PERK", "DESC", stru(UPERK_.desc) == "Hit harder"),
    T("PERK", "DATA", UPERK_.level == 30 && UPERK_.ranks == 5 && UPERK_.hidden == 1),
    T("PERK", "NNAM", UPERK_.next == 0xA01),
    T("PERK", "CTDA", raw_cond("PERK", UPERK_.conds) == 20.f),
    T("PERK", "PRKE", UPERK_.conds.count == 1),
    T("AVIF", "FULL", stru(row<OskRecTree>("PTRE", 0x12).name) == "One-handed"),
    T("AVIF", "DESC", stru(row<OskRecTree>("PTRE", 0x12).desc) == "Swords"),
    T("AVIF", "PNAM", NODE_[1] == 0x11),
    T("AVIF", "INAM", NODE_[0] == 7),
    T("AVIF", "XNAM", NODE_[2] == 2),
    T("AVIF", "YNAM", NODE_[3] == 3),
    T("AVIF", "HNAM", as_f(NODE_[4]) == 0.25f),
    T("AVIF", "VNAM", as_f(NODE_[5]) == 0.5f),
    T("AVIF", "CNAM", pair("PTRE", row<OskRecTree>("PTRE", 0x12).links) == Pair{7, 8}),
    T("COBJ", "CNTO", pair("COBJ", UCOBJ_.items) == Pair{0xA11, 3}),
    T("COBJ", "CTDA", raw_cond("COBJ", UCOBJ_.conds) == 21.f),
    T("COBJ", "CNAM", UCOBJ_.created == 0xA12),
    T("COBJ", "BNAM", UCOBJ_.bench == 0xA13),
    T("COBJ", "NAM1", UCOBJ_.count == 2),
    T("LSCR", "DESC", stru(ULSCR_.text) == "Dragons are back"),
    T("LSCR", "CTDA", raw_cond("LSCR", ULSCR_.conds) == 22.f),
    T("LSCR", "NNAM", stru(ULSCR_.model) == "meshes/loadscreenart/dragon.nif"),
    T("STAT", "MODL", stru(ULSCR_.model) == "meshes/loadscreenart/dragon.nif"),
    T("LSCR", "SNAM", ULSCR_.scale == 1.5f),
    T("LSCR", "RNAM", ULSCR_.rot[0] == 10 && ULSCR_.rot[2] == 30),
    T("LSCR", "ONAM", (s16)ULSCR_.yaw_range[0] == -40 && ULSCR_.yaw_range[1] == 50),
    T("LSCR", "XNAM", ULSCR_.offset[1] == 2.f),
    T("MESG", "DESC", stru(UMESG_.text) == "Really?"),
    T("MESG", "FULL", stru(UMESG_.title) == "Confirm"),
    T("MESG", "DNAM", UMESG_.flags == 1),
    T("MESG", "ITXT", UMESG_.buttons.count == 1),
    T("DOOR", "FULL", stru(row<OskRecUnam>("UNAM", 0x18).name) == "Gate"),
    T("FURN", "FULL", stru(row<OskRecUnam>("UNAM", 0x19).name) == "Forge"),
    T("FURN", "KWDA", row<OskRecFurn>("UFRN", 0x19).keyword == 0xA13),
    T("FURN", "WBDT", row<OskRecFurn>("UFRN", 0x19).bench == 1 && row<OskRecFurn>("UFRN", 0x19).skill == 10),
    T("FURN", "FNPR", row<OskRecFurn>("UFRN", 0x19).sleep == 1),
    T("FLOR", "FULL", stru(row<OskRecUnam>("UNAM", 0x1A).name) == "Nirnroot"),
    T("FLOR", "RNAM", stru(row<OskRecHarvest>("UHRV", 0x1A).verb) == "Pick"),
    T("FLOR", "PFIG", row<OskRecHarvest>("UHRV", 0x1A).item == 0xA21),
    T("TREE", "FULL", stru(row<OskRecUnam>("UNAM", 0x1B).name) == "Bush"),
    T("TREE", "PFIG", row<OskRecHarvest>("UHRV", 0x1B).item == 0xA22),
    T("FACT", "DATA", has("VEND", 0x1C)),
    T("FACT", "VEND", UVEND_.list == 0xA31),
    T("FACT", "VENC", UVEND_.chest == 0x301 && UVEND_.base == 0xA82),
    T("FACT", "VENV", UVEND_.from == 8 && UVEND_.to == 20 && UVEND_.only_stolen == 1 && UVEND_.not_list == 1),
    T("BOOK", "INAM", row<OskRecUbok>("UBOK", 0x1D).note == 1),
    T("QUST", "CNTO", row<OskRecAliasItem>("UALI", 1).quest == 0x1F && row<OskRecAliasItem>("UALI", 1).count == 4),
    T("WRLD", "FULL", stru(row<OskRecUnam>("UNAM", 0x20).name) == "Testland"),
    T("CELL", "FULL", stru(row<OskRecUnam>("UNAM", 0x2F0).name) == "Cellar"),
    T("CELL", "XOWN", row<OskRecOwn>("UOWN", 0x2F0).owner == 0xA81),
    T("REFR", "XOWN", row<OskRecOwn>("UOWN", 0x301).owner == 0xA83),
    T("REFR", "XLOC", row<OskRecLock>("ULCK", 0x301).level == 75 && row<OskRecLock>("ULCK", 0x301).key == 0xA84),
    USND_("WEAP", 0x21, 0xA61, 0xA62), USND_("ARMO", 0x22, 0xA63, 0xA64), USND_("AMMO", 0x23, 0xA65, 0xA66), USND_("ALCH", 0x24, 0xA67, 0xA68),
    USND_("INGR", 0x25, 0xA69, 0xA6A), USND_("MISC", 0x26, 0xA6B, 0xA6C), USND_("KEYM", 0x27, 0xA6D, 0xA6E),
    USND_("SLGM", 0x28, 0xA6F, 0xA70), USND_("SCRL", 0x29, 0xA71, 0xA72), USND_("BOOK", 0x1D, 0xA41, 0xA42),
};

// A world with one exterior cell.
static Bytes exterior(u32 world, std::initializer_list<Sub> world_subs, s16 gx, s16 gy, const Bytes &cell, u32 cell_form,
                      const Bytes &temporary, const Bytes &persistent = {}) {
    const Bytes kids = cat({group(cell_form, 8, persistent), group(cell_form, 9, temporary)});
    const Bytes block = group(grid_label((s16)(gx >> 5), (s16)(gy >> 5)), 4,
                              group(grid_label((s16)(gx >> 3), (s16)(gy >> 3)), 5, cat({cell, group(cell_form, 6, kids)})));
    return group(tag("WRLD"), 0, cat({raw("WRLD", world, world_subs), group(world, 1, block)}));
}

// ---- weather, climate, regions, image spaces, interior light ----
static thread_local env::Database t_env;
static thread_local std::vector<OskEnvRoom> t_rooms;
static bool convert_env(const esm::LoadOrder &lo) {
    t_env = env::Database();
    t_rooms.clear();
    std::string err;
    return env::convert(lo, t_env, &err) && env::read_rooms(lo, t_rooms, &err);
}
static Bytes ramp(int n, int first) {  // n bytes counting up
    Bytes b;
    for (int i = 0; i < n; i++) b.push_back((u8)(first + i));
    return b;
}
static Bytes glob_f(u32 form_id, const char *name, f32 v) { return grp("GLOB", form_id, {S("EDID", name), S("FNAM", pack(b8('f'))), S("FLTV", pack(v))}); }
static Bytes gmst_f(u32 form_id, const char *name, f32 v) { return grp("GMST", form_id, {S("EDID", name), S("DATA", pack(v))}); }
static Bytes env_plugin() {
    Bytes layers_f, layers_c;  // PNAM colours and JNAM alphas of 32 layers
    for (int i = 0; i < 128; i++) { put(layers_f, (f32)i / 256.f); put(layers_c, (u32)i); }
    const Bytes light = cat({ramp(12, 1), pack(10.f, 2000.f, 30, 40, 0.5f, 7000.f, 1.25f)});  // the 40 bytes XCLL and LGTM share
    const Bytes light92 = cat({light, ramp(24, 50), ramp(4, 80), pack(1.5f), ramp(4, 90), pack(0.75f, 100.f, 200.f, 0u)});
    return cat({
        grp("WTHR", 0x10, {S("EDID", "SkyTest"), S("00TX", "Sky\\Cloud0.dds"), S("10TX", "Sky\\Cloud1.dds"), S("20TX", "Sky\\Cloud2.dds"),
                           S("L0TX", "Sky\\CloudL.dds"), S("MNAM", pack(0xB01u)), S("NNAM", pack(0xB02u)), S("RNAM", ramp(32, 130)),
                           S("QNAM", ramp(32, 140)), S("PNAM", layers_c), S("JNAM", layers_f), S("NAM0", ramp(240, 1)),
                           S("FNAM", pack(1.f, 2.f, 3.f, 4.f, 5.f, 6.f, 7.f, 8.f)), S("DATA", ramp(19, 100)), S("NAM1", pack(1u << 2)),
                           S("NAM2", ramp(16, 200)), S("NAM3", ramp(16, 220)), S("IMSP", pack(0xB11u, 0xB12u, 0xB13u, 0xB14u)),
                           S("DALC", cat({ramp(28, 10), pack(2.f)})), S("DALC", cat({ramp(28, 60), pack(3.f)}))}),
        grp("WTHR", 0x1D, {S("20TX", "Sky\\Cloud2.dds")}),
        grp("CLMT", 0x11, {S("EDID", "DefaultClimate"), S("WLST", pack(0x10u, 75, 0xB21u)), S("FNAM", "Sky\\Sun.dds"), S("GNAM", "Sky\\Glare.dds"),
                           S("MODL", "Sky\\Stars.nif"), S("TNAM", pack(b8(30), b8(60), b8(96), b8(120), b8(9), b8(0xC3)))}),
        grp("REGN", 0x12, {S("EDID", "RegnTest"), S("WNAM", pack(0x20u)), S("RPLD", pack(0.f, 0.f, 10.f, 0.f, 10.f, 20.f)),
                           S("RDAT", pack(3u, b8(1), b8(60), h16(0))), S("RDWT", pack(0x10u, 40, 0xB22u))}),
        grp("IMGS", 0x13, {S("EDID", "ImgsTest"), S("HNAM", pack(1.f, 2.f, 3.f, 4.f, 5.f, 6.f, 7.f, 8.f, 9.f)), S("CNAM", pack(0.9f, 1.1f, 1.2f)),
                           S("TNAM", pack(0.1f, 0.2f, 0.3f, 0.4f))}),
        grp("LGTM", 0x14, {S("EDID", "LgtmTest"), S("DATA", light), S("DALC", cat({ramp(28, 30), pack(4.f)}))}),
        glob_f(0x15, "TimeScale", 10.f), glob_f(0x16, "GameHour", 6.5f), glob_f(0x17, "GameDaysPassed", 2.f),
        gmst_f(0x18, "fSunXExtreme", 401.f), gmst_f(0x19, "fSunYExtreme", 41.f), gmst_f(0x1A, "fSunZExtreme", -151.f),
        gmst_f(0x1B, "fSunDirXExtreme", 201.f), gmst_f(0x1C, "fWeatherTransAccel", 17.f),
        interior(0x2F0, {S("EDID", "CellLit"), S("DATA", pack(h16(0x181))), S("XCLL", light92), S("LTMP", pack(0xB31u)), S("XCIM", pack(0x13u)),
                         S("XCCM", pack(0x12u))},
                 raw("REFR", 0x301, {S("NAME", pack(0x1Fu)), S("XRMR", pack(0u)), S("LNAM", pack(0xB41u)), S("INAM", pack(0xB42u)), S("DATA", Bytes(24, 0))})),
        grp("WRLD", 0x20, {S("CNAM", pack(0x11u))}),
        grp("WRLD", 0x21, {S("WNAM", pack(0x20u)), S("PNAM", pack(h16(0x10)))}),
    });
}
static const OskEnvWeather &wthr() { return t_env.weathers[0x10].w; }
static OskEnvCloud cloud(u32 layer, u32 weather = 0x10) {  // with no layer of that number: texture_key 0
    for (const auto &c : t_env.weathers[weather].clouds) if (c.layer == layer) return c;
    return {};
}
static u64 tex(const char *path) { return osk_path_key(path); }
static const std::vector<Case> kEnv = {
    T("WTHR", "EDID", std::string(wthr().editor_id) == "SkyTest"),
    T("WTHR", "NAM0", wthr().color[OSK_WC_SKY_UPPER][1][0] == 5 && wthr().color[OSK_WC_WATER_MULT][3][2] == 239),
    T("WTHR", "NAM2", wthr().color[OSK_WC_SUN_GLARE][2][1] == 209),
    T("WTHR", "NAM3", wthr().color[OSK_WC_MOON_GLARE][0][0] == 220),
    T("WTHR", "DALC", wthr().dalc[0][1][0] == 14 && wthr().dalc[1][5][2] == 82 && wthr().dalc_specular[1][0] == 84 && wthr().dalc_fresnel[1] == 3.f),
    T("WTHR", "FNAM", wthr().fog_day_near == 1.f && wthr().fog_night_far == 4.f && wthr().fog_night_max == 8.f),
    T("WTHR", "DATA", wthr().wind_speed == 100 && wthr().sun_glare == 104 && wthr().precip_end == 107 && wthr().flags == (111 & 15) &&
                      wthr().lightning_color[2] == 114 && wthr().wind_dir_range == 118),
    T("WTHR", "IMSP", wthr().imagespace[0] == 0xB11 && wthr().imagespace[3] == 0xB14),
    T("WTHR", "MNAM", wthr().precipitation == 0xB01),
    T("WTHR", "NNAM", wthr().visual_effect == 0xB02),
    T("WTHR", "00TX", cloud(0).texture_key == tex("textures/sky/cloud0.dds")),
    T("WTHR", "10TX", cloud(1).texture_key == tex("textures/sky/cloud1.dds")),
    T("WTHR", "20TX", cloud(2, 0x1D).texture_key == tex("textures/sky/cloud2.dds")),
    T("WTHR", "L0TX", cloud(28).texture_key == tex("textures/sky/cloudl.dds")),
    T("WTHR", "NAM1", t_env.weathers[0x10].clouds.size() == 3 && cloud(2).texture_key == 0),
    T("WTHR", "RNAM", cloud(1).speed_y == 4),
    T("WTHR", "QNAM", cloud(1).speed_x == 14),
    T("WTHR", "PNAM", cloud(1).color[2][0] == 6),
    T("WTHR", "JNAM", cloud(1).alpha[3] == 7.f / 256.f),
    T("CLMT", "EDID", t_env.default_climate == 0x11 && std::string(t_env.climates[0x11].c.editor_id) == "DefaultClimate"),
    T("CLMT", "WLST", t_env.climates[0x11].list.size() == 1 && t_env.climates[0x11].list[0].weather == 0x10 &&
                      t_env.climates[0x11].list[0].chance == 75 && t_env.climates[0x11].list[0].global == 0xB21),
    T("CLMT", "FNAM", t_env.climates[0x11].c.sun_texture == tex("textures/sky/sun.dds")),
    T("CLMT", "GNAM", t_env.climates[0x11].c.glare_texture == tex("textures/sky/glare.dds")),
    T("CLMT", "MODL", t_env.climates[0x11].c.stars_model == tex("meshes/sky/stars.nif")),
    T("CLMT", "TNAM", t_env.climates[0x11].c.sunrise_begin == 5.f && t_env.climates[0x11].c.sunset_end == 20.f && t_env.climates[0x11].c.volatility == 9 &&
                      t_env.climates[0x11].c.moon_phase_days == 3 && t_env.climates[0x11].c.moons == 3),
    T("REGN", "EDID", std::string(t_env.regions[0x12].r.editor_id) == "RegnTest"),
    T("REGN", "WNAM", t_env.regions[0x12].r.world_form_id == 0x20),
    T("REGN", "RPLD", t_env.regions[0x12].polys.size() == 1 && t_env.regions[0x12].polys[0][2].y == 20.f),
    T("REGN", "RDAT", t_env.regions[0x12].r.priority == 60 && t_env.regions[0x12].r.override_flag == 1),
    T("REGN", "RDWT", t_env.regions[0x12].list.size() == 1 && t_env.regions[0x12].list[0].chance == 40 && t_env.regions[0x12].list[0].global == 0xB22),
    T("IMGS", "EDID", std::string(t_env.imagespaces[0x13].editor_id) == "ImgsTest"),
    T("IMGS", "HNAM", t_env.imagespaces[0x13].eye_adapt_speed == 1.f && t_env.imagespaces[0x13].white == 6.f && t_env.imagespaces[0x13].eye_adapt_strength == 9.f),
    T("IMGS", "CNAM", t_env.imagespaces[0x13].saturation == 0.9f && t_env.imagespaces[0x13].contrast == 1.2f),
    T("IMGS", "TNAM", t_env.imagespaces[0x13].tint_amount == 0.1f && t_env.imagespaces[0x13].tint[2] == 0.4f),
    T("LGTM", "EDID", std::string(t_env.templates[0x14].editor_id) == "LgtmTest"),
    T("LGTM", "DATA", t_env.templates[0x14].light.ambient[1] == 2 && t_env.templates[0x14].light.fog_far == 2000.f &&
                      t_env.templates[0x14].light.dir_rot_z == 40 && t_env.templates[0x14].light.fog_power == 1.25f),
    T("LGTM", "DALC", t_env.templates[0x14].light.dalc[2][0] == 38 && t_env.templates[0x14].light.fresnel == 4.f),
    T("GLOB", "EDID", t_env.timescale == 10.f && t_env.start_hour == 6.5f && t_env.start_days == 2.f),
    T("GLOB", "FLTV", t_env.timescale == 10.f && t_env.start_hour == 6.5f && t_env.start_days == 2.f),
    T("GMST", "EDID", t_env.sun_x == 401.f && t_env.sun_dir_x == 201.f),
    T("GMST", "DATA", t_env.sun_y == 41.f && t_env.sun_z == -151.f && t_env.trans_accel == 17.f),
    T("CELL", "EDID", std::string(t_env.interiors[0x2F0].editor_id) == "CellLit"),
    T("CELL", "DATA", t_env.interiors[0x2F0].i.flags == (OSK_ENV_INTERIORF_SHOW_SKY | OSK_ENV_INTERIORF_SKY_LIGHTING)),
    T("CELL", "XCLL", t_env.interiors[0x2F0].i.light.directional[0] == 5 && t_env.interiors[0x2F0].i.light.clip_distance == 7000.f &&
                      t_env.interiors[0x2F0].i.light.dalc[5][0] == 70 && t_env.interiors[0x2F0].i.light.fog_far_color[0] == 90 &&
                      t_env.interiors[0x2F0].i.light.light_fade_end == 200.f),
    T("CELL", "LTMP", t_env.interiors[0x2F0].i.lighting_template == 0xB31),
    T("CELL", "XCIM", t_env.interiors[0x2F0].i.imagespace == 0x13),
    T("CELL", "XCCM", t_env.interiors[0x2F0].i.sky_region == 0x12),
    T("WRLD", "CNAM", t_env.worlds[0x20].climate == 0x11),
    T("WRLD", "WNAM", t_env.worlds[0x21].parent == 0x20),
    T("WRLD", "PNAM", t_env.worlds[0x21].climate == 0x11),
    T("REFR", "XRMR", t_rooms.size() == 1),
    T("REFR", "LNAM", t_rooms.size() == 1 && t_rooms[0].lighting_template == 0xB41),
    T("REFR", "INAM", t_rooms.size() == 1 && t_rooms[0].imagespace == 0xB42),
};

// ---- sound descriptors, music, acoustics, footsteps, combat sounds ----
static thread_local oskaud::SoundRecords t_snd;
static thread_local std::vector<u8> t_ssc, t_csnd;
static bool convert_sound(const esm::LoadOrder &lo) {
    t_snd = oskaud::read_sound_records(lo);
    ossc::Options opt;
    opt.footstep_set = 0x40;
    t_ssc = ossc::build(lo, opt, nullptr);
    t_csnd = combatsnd::build(lo, nullptr);
    return true;
}
static Bytes now_hour(f32 hour, u8 op) { return ctda(hour, 18, 0, op); }  // GetCurrentTime
static Bytes sound_plugin() {
    return cat({
        grp("SNCT", 0x10, {S("EDID", "AudioCategoryAMB"), S("FNAM", pack(5u)), S("PNAM", pack(0x11u)), S("VNAM", pack(h16(1234))), S("UNAM", pack(h16(4321)))}),
        grp("SOPM", 0x12, {S("NAM1", pack(b8(1), b8(0), b8(0), b8(45))), S("MNAM", pack(1u)), S("ONAM", ramp(24, 1)),
                           S("ANAM", cat({pack(0u, 250.f, 3000.f), ramp(5, 60)}))}),
        grp("SNDR", 0x13, {S("EDID", "AmbTest"), S("ANAM", "Sound\\FX\\Wind.wav"), S("GNAM", pack(0x10u)), S("ONAM", pack(0x12u)),
                           S("CTDA", now_hour(12.f, 4 << 5)), S("LNAM", pack(b8(0), b8(8), b8(0), b8(0))), S("BNAM", pack(b8(-3), b8(4), b8(55), b8(6), h16(700)))}),
        grp("SOUN", 0x14, {S("SDSC", pack(0x13u))}),
        grp("VTYP", 0x15, {S("EDID", "MaleTest")}),
        grp("RACE", 0x16, {S("DATA", cat({Bytes(32, 0), pack(1u)})), S("VTCK", pack(0x15u, 0u)), S("NAM4", pack(0x30u)), S("NAM5", pack(0x35u)), S("WNAM", pack(0x50u))}),
        grp("QUST", 0x17, {S("EDID", "QustVoice")}),
        group(tag("DIAL"), 0, cat({raw("DIAL", 0x18, {S("QNAM", pack(0x17u))}), group(0x18, 7, raw("INFO", 0x19, {S("DATA", pack(0u))}))})),
        // music
        grp("MUST", 0x20, {S("EDID", "TrackPalette"), S("CNAM", pack(0x23F678C3u)), S("SNAM", pack(0x21u))}),
        grp("MUST", 0x21, {S("EDID", "TrackSingle"), S("CNAM", pack(0x6ED7E048u)), S("FLTV", pack(90.f)), S("DNAM", pack(2.5f)), S("ANAM", "Data\\Music\\Song.wav"),
                           S("LNAM", pack(1.f, 80.f, 3u)), S("CTDA", now_hour(6.f, 4 << 5))}),
        grp("MUSC", 0x22, {S("EDID", "MUSExploreTest"), S("FNAM", pack(4u)), S("PNAM", pack(h16(70), h16(80))), S("WNAM", pack(1.5f)), S("TNAM", pack(0x20u, 0x21u))}),
        grp("REGN", 0x23, {S("WNAM", pack(0x80u)), S("RDAT", pack(7u, b8(0), b8(33), h16(0))), S("RDMO", pack(0x22u)), S("RDSA", pack(0x14u, 3u, 0.4f))}),
        grp("WTHR", 0x24, {S("SNAM", pack(0x13u, 2u))}),
        // acoustics
        grp("REVB", 0x25, {S("EDID", "RevbCave"), S("DATA", cat({pack(h16(1800), h16(5000)), ramp(10, 1)}))}),
        grp("ASPC", 0x26, {S("SNAM", pack(0x13u)), S("RDAT", pack(0x23u)), S("BNAM", pack(0x25u))}),
        grp("WATR", 0x27, {S("SNAM", pack(0x13u))}),
        grp("KYWD", 0x28, {S("EDID", "LocTypeTown")}),
        grp("LCTN", 0x29, {S("KWDA", pack(0x28u))}),
        grp("ACTI", 0x2A, {S("SNAM", pack(0xC01u))}), grp("MSTT", 0x2B, {S("SNAM", pack(0xC02u))}), grp("LIGH", 0x2C, {S("SNAM", pack(0xC03u))}),
        // materials, impacts, footsteps
        grp("MATT", 0x30, {S("EDID", "MaterialDirt"), S("HNAM", pack(0x34u))}),
        grp("MATT", 0x31, {S("EDID", "MaterialStone")}),
        grp("MATT", 0x32, {S("EDID", "MaterialStairsStone"), S("PNAM", pack(0x31u))}),
        grp("IPCT", 0x33, {S("SNAM", pack(0xC11u))}), grp("IPCT", 0x36, {S("SNAM", pack(0xC12u))}),
        grp("IPDS", 0x34, {S("PNAM", pack(0x30u, 0x33u)), S("PNAM", pack(0x31u, 0x36u))}),
        grp("IPDS", 0x35, {S("PNAM", pack(0x30u, 0x36u))}),
        grp("FSTP", 0x38, {S("DATA", pack(0x34u)), S("ANAM", "FootLeft")}),
        grp("FSTS", 0x40, {S("EDID", "DefaultFootstepSet"), S("XCNT", pack(1u, 0u, 0u, 0u, 0u)), S("DATA", pack(0x38u))}),
        grp("FSTS", 0x41, {S("EDID", "FSTBarefootFootstepSet"), S("XCNT", pack(0u, 0u, 0u, 0u, 0u)), S("DATA")}),
        // what swings, blocks and walks
        grp("WEAP", 0x48, {S("EDID", "HuntingBow"), S("INAM", pack(0x35u)), S("BAMT", pack(0x31u)), S("NAM9", pack(0xC22u)), S("NAM8", pack(0xC23u)),
                           S("TNAM", pack(0xC21u))}),
        grp("WEAP", 0x49, {S("CNAM", pack(0x48u))}),
        grp("ARMO", 0x4A, {S("BAMT", pack(0x31u)), S("BIDS", pack(0x34u))}),
        grp("RACE", 0x4B, {S("WNAM", pack(0x51u))}),
        grp("ARMO", 0x50, {S("MODL", pack(0x52u)), S("MODL", pack(0x53u))}),
        grp("ARMO", 0x51, {S("MODL", pack(0x52u)), S("MODL", pack(0x54u))}),
        grp("ARMA", 0x52, {S("SNDD", pack(0x40u))}),  // fits nobody in particular
        grp("ARMA", 0x53, {S("RNAM", pack(0x16u)), S("SNDD", pack(0x41u))}),
        grp("ARMA", 0x54, {S("MODL", pack(0x4Bu)), S("SNDD", pack(0x41u))}),
        grp("TXST", 0x56, {S("TX00", "Landscape\\Rock.dds")}),
        grp("LTEX", 0x57, {S("TNAM", pack(0x56u)), S("MNAM", pack(0x31u))}),
        interior(0x2F0, {S("DATA", pack(h16(1))), S("XCMO", pack(0x22u)), S("XLCN", pack(0x29u)), S("XCLR", pack(0x23u)), S("XCAS", pack(0x26u)),
                         S("XCWT", pack(0x27u))},
                 cat({raw("REFR", 0x301, {S("NAME", pack(0x2Au)), S("DATA", pack(1.f, 2.f, 3.f, 0.f, 0.f, 0.f))}),
                      raw("REFR", 0x302, {S("NAME", pack(0x2Bu)), S("DATA", pack(4.f, 5.f, 6.f, 0.f, 0.f, 0.f))}),
                      raw("REFR", 0x303, {S("NAME", pack(0x2Cu)), S("DATA", pack(7.f, 8.f, 9.f, 0.f, 0.f, 0.f))})})),
        exterior(0x80, {}, 1, -2, raw("CELL", 0x2F1, {S("DATA", pack(h16(0))), S("XCLC", pack(1, -2, 0u)), S("XCMO", pack(0x22u))}), 0x2F1, {}),
    });
}
template <typename R> static R ssc(u32 sec, u32 form_id, u32 R::*key) {  // the section's row whose `key` field is form_id
    u32 n = 0;
    const R *r = (const R *)osk_ssc_section(t_ssc.data(), sec, &n);
    for (u32 i = 0; i < n; i++) if (r[i].*key == form_id) return r[i];
    return R{};
}
template <typename R> static R ssx(u32 sec, u32 form_id, u32 R::*key) {  // the same for the extension's sections
    u32 n = 0;
    const R *r = (const R *)osk_ssc_ext_section(t_ssc.data(), (u32)t_ssc.size(), sec, &n);
    for (u32 i = 0; i < n; i++) if (r[i].*key == form_id) return r[i];
    return R{};
}
static u32 ssc_ref(u32 i) { u32 n = 0; const u32 *r = (const u32 *)osk_ssc_section(t_ssc.data(), OSK_SSC_SEC_REFS, &n); return i < n ? r[i] : ~0u; }
static oskaud::SoundDescriptor sndr() { return t_snd.descriptors.size() == 1 ? t_snd.descriptors[0] : oskaud::SoundDescriptor(); }
#define TRACK_(id) ssc<OskSscTrack>(OSK_SSC_SEC_TRACKS, id, &OskSscTrack::form_id)
#define MUSC_ ssc<OskSscMusicType>(OSK_SSC_SEC_MUSIC_TYPES, 0x22, &OskSscMusicType::form_id)
#define SREGN_ ssc<OskSscRegion>(OSK_SSC_SEC_REGIONS, 0x23, &OskSscRegion::form_id)
#define SCELL_(id) ssc<OskSscCell>(OSK_SSC_SEC_CELLS, id, &OskSscCell::form_id)
#define EMIT_(id) ssc<OskSscEmitter>(OSK_SSC_SEC_EMITTERS, id, &OskSscEmitter::ref_form_id)
#define STEP_(crc) ssc<OskSscFootstep>(OSK_SSC_SEC_FOOTSTEPS, crc, &OskSscFootstep::material_crc)
#define SNCT_ ssx<OskSscSoundCategory>(OSK_SSC_EXT_SNCT, 0x10, &OskSscSoundCategory::form_id)
#define SOPM_ ssx<OskSscSoundOutput>(OSK_SSC_EXT_SOPM, 0x12, &OskSscSoundOutput::form_id)
#define REVB_ ssx<OskSscReverb>(OSK_SSC_EXT_REVERBS, 0x25, &OskSscReverb::form_id)
#define ASPC_ ssx<OskSscAcousticSpace>(OSK_SSC_EXT_ACOUSTIC_SPACES, 0x26, &OskSscAcousticSpace::form_id)
#define ACOU_ ssx<OskSscCellAcoustic>(OSK_SSC_EXT_CELL_ACOUSTICS, 0x2F0, &OskSscCellAcoustic::cell_form_id)
#define RSND_ ssc<OskSscRegionSound>(OSK_SSC_SEC_REGION_SOUNDS, 0x14, &OskSscRegionSound::sound)

static const OskCsndHeader &csh() { return *(const OskCsndHeader *)t_csnd.data(); }
template <typename R> static R csnd(u32 offset, u32 count, u32 form_id) {
    const R *r = (const R *)(t_csnd.data() + offset);
    for (u32 i = 0; i < count; i++) if (r[i].form == form_id) return r[i];
    return R{};
}
static u32 csnd_sound(u16 i) { return i < csh().sound_count ? ((const u32 *)(t_csnd.data() + csh().sound_offset))[i] : 0; }
static u32 csnd_hit(u16 set, u16 mat) {  // the sound of an impact set on material index `mat` (0 dirt, 1 stone, 2 stone stairs)
    if (set >= csh().set_count || mat >= csh().mat_count) return 0;
    return csnd_sound(((const u16 *)(t_csnd.data() + csh().matrix_offset))[set * csh().mat_count + mat]);
}
static OskCsndStep csnd_step() { return csh().step_count == 1 ? *(const OskCsndStep *)(t_csnd.data() + csh().step_offset) : OskCsndStep{}; }
static OskCsndLand csnd_land() { return csh().land_count == 1 ? *(const OskCsndLand *)(t_csnd.data() + csh().land_offset) : OskCsndLand{}; }
static u32 csnd_havok(u16 mat) { return csnd_hit(((const u16 *)(t_csnd.data() + csh().havok_offset))[mat], 0); }
#define CWEAP_(id) csnd<OskCsndWeapon>(csh().weapon_offset, csh().weapon_count, id)
#define CARMO_ csnd<OskCsndArmor>(csh().armor_offset, csh().armor_count, 0x4A)
#define CRACE_(id) csnd<OskCsndRace>(csh().race_offset, csh().race_count, id)
static const std::vector<Case> kSound = {
    T("SNCT", "EDID", std::string(SNCT_.name) == "AudioCategoryAMB" && SNCT_.category == OSK_SCAT_AMBIENT),
    T("SNCT", "FNAM", SNCT_.flags == 5),
    T("SNCT", "PNAM", SNCT_.parent_form_id == 0x11),
    T("SNCT", "VNAM", SNCT_.static_vol_u16 == 1234),
    T("SNCT", "UNAM", SNCT_.default_menu_u16 == 4321),
    T("SOPM", "NAM1", SOPM_.nam1_flags == 1 && SOPM_.reverb_send_pct == 45 && sndr().d.reserved == 46),
    T("SOPM", "MNAM", SOPM_.mnam_type == 1),
    T("SOPM", "ONAM", SOPM_.has_onam == 1 && SOPM_.onam_weights[23] == 24),
    T("SOPM", "ANAM", sndr().d.min_distance == 250.f && sndr().d.max_distance == 3000.f && sndr().d.curve[4] == 64 && (sndr().d.flags & OSK_SDESC_3D)),
    T("SNDR", "EDID", sndr().editor_id == "AmbTest"),
    T("SNDR", "ANAM", sndr().files == std::vector<std::string>{"sound/fx/wind.wav"}),
    T("SNDR", "GNAM", sndr().d.category == OSK_SCAT_AMBIENT &&
                      ssx<OskSscSndrLink>(OSK_SSC_EXT_SNDR_LINKS, 0x13, &OskSscSndrLink::sndr_form_id).sndr_form_id == 0x13 &&
                      ssx<OskSscSndrLink>(OSK_SSC_EXT_SNDR_LINKS, 0x13, &OskSscSndrLink::sndr_form_id).snct_index == 0),
    T("SNDR", "ONAM", sndr().d.min_distance == 250.f &&
                      ssx<OskSscSndrLink>(OSK_SSC_EXT_SNDR_LINKS, 0x13, &OskSscSndrLink::sndr_form_id).sopm_index == 0),
    T("SNDR", "LNAM", (sndr().d.flags & OSK_SDESC_LOOP) != 0),
    T("SNDR", "BNAM", sndr().d.freq_shift_pct == -3 && sndr().d.freq_var_pct == 4 && sndr().d.priority == 55 && sndr().d.db_var == 6 &&
                      sndr().d.static_atten_cdb == 700),
    T("SNDR", "CTDA", RSND_.hour_mask == 0xFFFFFFull),
    T("SOUN", "SDSC", t_snd.aliases.size() == 1 && t_snd.aliases[0] == std::make_pair(0x14u, 0x13u) && RSND_.hour_mask == 0xFFFFFFull),
    T("RACE", "DATA", t_snd.player_voice_types == std::vector<std::string>{"maletest"}),
    T("RACE", "VTCK", t_snd.player_voice_types == std::vector<std::string>{"maletest"}),
    T("VTYP", "EDID", t_snd.player_voice_types == std::vector<std::string>{"maletest"}),
    T("DIAL", "QNAM", t_snd.info_quest[0x19] == "QustVoice"),
    T("QUST", "EDID", t_snd.info_quest[0x19] == "QustVoice"),
    T("MUST", "EDID", std::string(TRACK_(0x21).name) == "TrackSingle"),
    T("MUST", "CNAM", TRACK_(0x20).type == OSK_SSC_TRK_PALETTE),
    T("MUST", "FLTV", TRACK_(0x21).duration == 90.f),
    T("MUST", "DNAM", TRACK_(0x21).fade_out == 2.5f),
    T("MUST", "ANAM", TRACK_(0x21).key == osk_path_key("music/song.xwm")),
    T("MUST", "LNAM", ssx<OskSscTrackLoop>(OSK_SSC_EXT_TRACK_LOOPS, 1, &OskSscTrackLoop::track_index).loop_end_sec == 80.f &&
                      ssx<OskSscTrackLoop>(OSK_SSC_EXT_TRACK_LOOPS, 1, &OskSscTrackLoop::track_index).loop_count == 3),
    T("MUST", "CTDA", TRACK_(0x21).hour_mask == 0xFFFull),
    T("MUST", "SNAM", TRACK_(0x20).child_count == 1 && ssc_ref(TRACK_(0x20).first_child) == 1),
    T("MUSC", "EDID", std::string(MUSC_.name) == "MUSExploreTest" && MUSC_.kind == OSK_SSC_MUS_EXPLORE),
    T("MUSC", "FNAM", MUSC_.flags == OSK_SSC_MUSF_CYCLE),
    T("MUSC", "PNAM", MUSC_.priority == 70 && MUSC_.ducking_cdb == 80),
    T("MUSC", "WNAM", MUSC_.fade == 1.5f),
    T("MUSC", "TNAM", MUSC_.track_count == 2 && ssc_ref(MUSC_.first_track + 1) == 1),
    T("REGN", "WNAM", SREGN_.world == 0x80),
    T("REGN", "RDAT", SREGN_.priority == 33),
    T("REGN", "RDMO", SREGN_.form_id == 0x23 && SREGN_.music_type == 0),
    T("REGN", "RDSA", SREGN_.sound_count == 1 && RSND_.flags == 3 && RSND_.chance == 0.4f),
    T("WTHR", "SNAM", ssc<OskSscWeatherSound>(OSK_SSC_SEC_WEATHER_SOUNDS, 0x24, &OskSscWeatherSound::weather_form_id).sound == 0x13 &&
                      ssc<OskSscWeatherSound>(OSK_SSC_SEC_WEATHER_SOUNDS, 0x24, &OskSscWeatherSound::weather_form_id).type == OSK_SSC_WS_WIND),
    T("REVB", "EDID", std::string(REVB_.name) == "RevbCave"),
    T("REVB", "DATA", REVB_.decay_ms == 1800 && REVB_.hf_ref_hz == 5000 && REVB_.room_filter_db == 1 && REVB_.decay_hf_ratio_pct == 5 && REVB_.flags == 10),
    T("ASPC", "SNAM", ASPC_.ambient_sound == 0x13),
    T("ASPC", "RDAT", ASPC_.region_override == 0x23),
    T("ASPC", "BNAM", ASPC_.form_id == 0x26 && ASPC_.reverb_index == 0),
    T("WATR", "SNAM", ssx<OskSscWaterSound>(OSK_SSC_EXT_WATER_SOUNDS, 0x27, &OskSscWaterSound::water_form_id).ambient_sound == 0x13),
    T("KYWD", "EDID", SCELL_(0x2F0).flags & OSK_SSC_CELL_TOWN),
    T("LCTN", "KWDA", SCELL_(0x2F0).flags & OSK_SSC_CELL_TOWN),
    T("CELL", "DATA", SCELL_(0x2F0).form_id == 0x2F0 && ACOU_.flags == 1),
    T("CELL", "XCMO", SCELL_(0x2F0).form_id == 0x2F0 && SCELL_(0x2F0).music_type == 0),
    T("CELL", "XLCN", SCELL_(0x2F0).location == 0x29),
    T("CELL", "XCLR", SCELL_(0x2F0).region_count == 1 && ssc_ref(SCELL_(0x2F0).first_region) == 0),
    T("CELL", "XCAS", ACOU_.cell_form_id == 0x2F0 && ACOU_.acoustic_space_index == 0),
    T("CELL", "XCWT", ACOU_.water_form_id == 0x27),
    T("CELL", "XCLC", SCELL_(0x2F1).world == 0x80 && SCELL_(0x2F1).grid_x == 1 && SCELL_(0x2F1).grid_y == -2),
    T("ACTI", "SNAM", EMIT_(0x301).sound == 0xC01 && EMIT_(0x301).base_type == OSK_SSC_EMIT_ACTI),
    T("MSTT", "SNAM", EMIT_(0x302).sound == 0xC02 && EMIT_(0x302).base_type == OSK_SSC_EMIT_MSTT),
    T("LIGH", "SNAM", EMIT_(0x303).sound == 0xC03 && EMIT_(0x303).base_type == OSK_SSC_EMIT_LIGH),
    T("REFR", "NAME", EMIT_(0x301).sound == 0xC01),
    T("REFR", "DATA", EMIT_(0x303).pos[2] == 9.f),
    T("MATT", "EDID", csh().mat_dirt == 0 && csh().mat_stone == 1 && STEP_(0).walk == 0xC11),
    T("MATT", "PNAM", STEP_(899511101u).walk == 0xC12 && csnd_hit(CARMO_.set, 2) == 0xC12),
    T("MATT", "HNAM", csnd_havok(0) == 0xC11),
    T("IPCT", "SNAM", STEP_(0).walk == 0xC11),
    T("IPDS", "PNAM", STEP_(3741512247u).walk == 0xC12 && csnd_hit(csh().arrow_set, 0) == 0xC12),
    T("FSTP", "DATA", STEP_(0).walk == 0xC11 && csnd_hit(csnd_step().set, 0) == 0xC11),
    T("FSTP", "ANAM", STEP_(0).walk == 0xC11 && csnd_step().tag == osk_csnd_tag("FootLeft")),
    T("FSTS", "EDID", csh().feet_default == 0 && csh().feet_bare == 1),
    T("FSTS", "XCNT", csh().step_count == 1 && STEP_(0).walk == 0xC11),
    T("FSTS", "DATA", csh().step_count == 1 && STEP_(0).walk == 0xC11),
    T("WEAP", "EDID", csnd_hit(csh().arrow_set, 0) == 0xC12),
    T("WEAP", "TNAM", csnd_sound(CWEAP_(0x48).swing) == 0xC21),
    T("WEAP", "NAM9", csnd_sound(CWEAP_(0x48).draw) == 0xC22),
    T("WEAP", "NAM8", csnd_sound(CWEAP_(0x48).sheathe) == 0xC23),
    T("WEAP", "INAM", csnd_hit(CWEAP_(0x48).set, 0) == 0xC12),
    T("WEAP", "BAMT", CWEAP_(0x48).block_mat == 1),
    T("WEAP", "CNAM", csnd_sound(CWEAP_(0x49).swing) == 0xC21),
    T("ARMO", "BAMT", CARMO_.mat == 1),
    T("ARMO", "BIDS", csnd_hit(CARMO_.set, 1) == 0xC12),
    T("RACE", "NAM4", CRACE_(0x16).form == 0x16 && CRACE_(0x16).mat == 0),
    T("RACE", "NAM5", csnd_hit(CRACE_(0x16).set, 0) == 0xC12),
    T("RACE", "WNAM", CRACE_(0x16).feet == 1),
    T("ARMO", "MODL", CRACE_(0x16).feet == 1),
    T("ARMA", "SNDD", CRACE_(0x16).feet == 1),
    T("ARMA", "RNAM", CRACE_(0x16).feet == 1),
    T("ARMA", "MODL", CRACE_(0x4B).feet == 1),
    T("TXST", "TX00", csnd_land().key == osk_path_key("textures/landscape/rock.dds")),
    T("LTEX", "TNAM", csnd_land().key == osk_path_key("textures/landscape/rock.dds")),
    T("LTEX", "MNAM", csnd_land().mat == 1),
};

// ---- worlds, cells, references, terrain, water, grass, navigation ----
struct WorldOut {
    world::Result world;
    cell::InteriorResult interiors;
    std::vector<world::WorldInfo> worlds;
    std::map<u32, std::pair<cell::RefOut, cell::BaseInfo>> refs;
    world::LandData land;
    OskWaterType water;
    landscape::GrassBuilder grass;
    std::vector<nav::Payload> nav;
    nav::Stats nav_stats;
};
static thread_local std::unique_ptr<WorldOut> t_world;
static bool convert_worlds(const esm::LoadOrder &lo) {
    t_world = std::make_unique<WorldOut>();
    WorldOut &o = *t_world;
    std::string err, report;
    world::Options wo;
    wo.world = "TestWorld";
    wo.tree_lod = false;
    cell::InteriorOptions io;
    io.all = true;
    nav::Options no;
    no.interior_cells = {0x2F0};
    o.worlds = world::list_worlds(lo);
    world::convert_world(lo, wo, o.world, &err);  // finds no world once its EDID is gone: the predicates see an empty result
    cell::convert_interiors(lo, io, o.interiors, &err);
    nav::convert(lo, no, o.nav, o.nav_stats, report, &err);
    cell::BaseCache bases(lo);
    for (const auto &r : lo.records()) {
        esm::RecordData d;
        if (!lo.read(r, d)) return false;
        if (r.type == tag("REFR")) {
            cell::RefOut ro;
            if (cell::decode_ref(lo, r, d, bases, ro)) o.refs[r.form_id] = {ro, *ro.base};
        } else if (r.type == tag("LAND")) {
            world::parse_land(lo, r, d, o.land);
        } else if (r.type == tag("WATR") && r.form_id == 0xA0) {
            std::vector<std::string> noise;
            landscape::decode_watr(lo, r, d, o.water, noise);
        }
    }
    o.grass.set_for_ltex(lo, 0xA3);
    return true;
}
static Bytes nvnm() {  // one triangle: edge 0 open, edge 1 a link to another mesh, edge 2 open; a door on it
    return cat({pack(12u, 0u, 0u, 0x2F0u), pack(3u, 0.f, 0.f, 0.f, 100.f, 0.f, 0.f, 0.f, 100.f, 0.f),
                pack(1u, h16(0), h16(1), h16(2), h16(0xFFFF), h16(0), h16(0xFFFF), h16(OSK_NAVT_EDGE_LINK1 | OSK_NAVT_PREFERRED), h16(0)),
                pack(1u, 0u, 0xC3Fu, h16(0)), pack(1u, h16(0), 0u, 0x305u), pack(0u),
                pack(0u, 0.f, 0.f, 0.f, 0.f, 0.f, 100.f, 100.f, 0.f)});
}
static Bytes world_plugin() {
    Bytes vhgt = pack(10.f), watr(228, 0), gras = pack(b8(40), b8(5), b8(50), b8(0), h16(30), h16(0), 2u, 16.f, 0.25f, 0.5f, 7.f, b8(5), b8(0), h16(0));
    vhgt.resize(4 + 33 * 33 + 3, 0);
    vhgt[4] = 2;  // the first row starts 2 higher
    auto at = [](Bytes &b, size_t o, auto v) { std::memcpy(&b[o], &v, sizeof v); };
    at(watr, 16, 100.f); at(watr, 24, 0.25f); at(watr, 36, 900.f); at(watr, 40, 0x00030201u); at(watr, 172, 64.f); at(watr, 224, 11.f);
    const Bytes zero(24, 0);
    const Bytes light92 = cat({ramp(12, 1), pack(10.f, 2000.f, 30, 40, 0.5f, 7000.f, 1.25f), ramp(24, 50), ramp(4, 80), pack(1.5f), ramp(4, 90),
                               pack(0.75f, 100.f, 200.f, 0u)});
    const Bytes ext_refs = cat({raw("REFR", 0x401, {S("NAME", pack(0xB0u)), S("DATA", pack(100.f, 200.f, 300.f, 0.f, 0.f, 0.f))}),
                                raw("LAND", 0x402, {S("DATA", pack(31u)), S("VNML", ramp(33 * 33 * 3, 1)), S("VHGT", vhgt), S("VCLR", ramp(33 * 33 * 3, 3)),
                                                    S("BTXT", pack(0xA3u, b8(0), b8(0), h16(0xFFFF))), S("ATXT", pack(0xA4u, b8(0), b8(0), h16(0))),
                                                    S("VTXT", pack(h16(7), h16(0), 0.5f))})});
    const Bytes in_refs = cat({
        raw("REFR", 0x301, {S("NAME", pack(0xB0u)), S("XSCL", pack(2.f)), S("XESP", pack(0x302u, b8(1), b8(0), h16(0))), S("DATA", pack(1.f, 2.f, 3.f, 0.f, 0.f, 0.5f))}),
        raw("REFR", 0x302, {S("NAME", pack(0xB1u)), S("XRDS", pack(-20.f)), S("XLIG", pack(5.f, 0.5f, 600.f, 0.25f)), S("DATA", zero)}),
        raw("REFR", 0x303, {S("NAME", pack(0xB2u)), S("XMRK"), S("FULL", "Whitetown"), S("TNAM", pack(b8(3), b8(0))), S("DATA", zero)}),
        raw("REFR", 0x305, {S("NAME", pack(0xB3u)), S("XTEL", pack(0x306u, 7.f, 8.f, 9.f, 0.f, 0.f, 1.f, 1u)), S("XLOC", pack(b8(75), b8(0), h16(0), 0xC01u, b8(4), b8(0), h16(0))),
                            S("XLKR", pack(0xC02u, 0xC03u)), S("DATA", zero)}),
        raw("REFR", 0x306, {S("NAME", pack(0xB3u)), S("XTEL", pack(0x305u, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0u)), S("DATA", zero)}),
        raw("REFR", 0x307, {S("NAME", pack(0xB2u)), S("XRMR", pack(1u)), S("LNAM", pack(0xC04u)), S("XLRM", pack(0xC05u)),
                            S("XPRM", pack(10.f, 20.f, 30.f, 0.f, 0.f, 0.f, 0.f, 1u)), S("DATA", zero)}),
        raw("REFR", 0x308, {S("NAME", pack(0xB2u)), S("XPOD", pack(0xC06u, 0xC07u)), S("XMBO", pack(4.f, 5.f, 6.f)), S("DATA", zero)}),
        raw("REFR", 0x309, {S("NAME", pack(0xB4u)), S("XOWN", pack(0xC08u)), S("DATA", pack(10.f, 10.f, 0.f, 0.f, 0.f, 0.75f))}),
        raw("REFR", 0x30A, {S("NAME", pack(0xB5u)), S("DATA", zero)}),
        raw("REFR", 0x30B, {S("NAME", pack(0xB6u)), S("DATA", zero)}),
        raw("REFR", 0x30C, {S("NAME", pack(0xB7u)), S("DATA", zero)}),
        raw("NAVM", 0x310, {S("NVNM", nvnm())}),
    });
    return cat({
        grp("KYWD", 0x90, {S("EDID", "isGrindstone")}),
        grp("TXST", 0x91, {S("TX00", "Landscape\\Rock.dds")}),
        grp("WATR", 0xA0, {S("EDID", "WaterTest"), S("ANAM", pack(b8(60))), S("FNAM", pack(b8(1))), S("TNAM", pack(0xC11u)), S("INAM", pack(0xC12u)),
                           S("DNAM", watr), S("NAM0", pack(1.f, 2.f, 3.f)), S("NAM1", pack(4.f, 5.f, 6.f)), S("NAM2", "Water\\N1.dds"),
                           S("NAM3", "Water\\N2.dds"), S("NAM4", "Water\\N3.dds")}),
        grp("GRAS", 0xA2, {S("EDID", "GrasTest"), S("OBND", bounds(9)), S("MODL", "Landscape\\Grass.nif"), S("DATA", gras)}),
        grp("LTEX", 0xA3, {S("TNAM", pack(0x91u)), S("GNAM", pack(0xA2u))}),
        grp("LTEX", 0xA4, {S("TNAM", pack(0x91u))}),
        grp("STAT", 0xB0, {S("MODL", "Arch\\Wall.nif")}),
        grp("LIGH", 0xB1, {S("DATA", pack(-1, 256u, 0x00102030u, 0x8u, 2.f, 80.f, 3.f, 4.f, 5.f, 6.f, 0u, 0.f)), S("FNAM", pack(1.25f))}),
        grp("ACTI", 0xB2, {S("WNAM", pack(0xA0u)), S("MODL", "Water\\Plane.nif")}),
        grp("DOOR", 0xB3, {S("MODL", "Arch\\Door.nif")}),
        grp("FURN", 0xB4, {S("EDID", "CommonChair")}), grp("FURN", 0xB5, {S("MODL", "Furniture\\Bedroll.nif")}), grp("FURN", 0xB6, {S("KWDA", pack(0x90u))}),
        grp("MSTT", 0xB7, {S("MODL", "Arch\\Wheel.nif")}),
        interior(0x2F0, {S("EDID", "CellTest"), S("FULL", "Test Hall"), S("DATA", pack(h16(3))), S("XCLW", pack(64.f)), S("XCWT", pack(0xA0u)),
                         S("XCLL", light92), S("LTMP", pack(0xC21u)), S("XCAS", pack(0xC22u)), S("XCMO", pack(0xC23u)), S("XCIM", pack(0xC24u)),
                         S("XEZN", pack(0xC25u)), S("XLCN", pack(0xC26u)), S("XOWN", pack(0xC27u))}, {}, in_refs),
        exterior(0x80, {S("EDID", "TestWorld"), S("FULL", "Test Land"), S("DNAM", pack(-2048.f, -1024.f)), S("NAM2", pack(0xA0u)), S("NAM3", pack(0xA0u)),
                        S("NAM4", pack(-512.f)), S("DATA", pack(b8(1)))}, 0, 0,
                 raw("CELL", 0x2F1, {S("DATA", pack(h16(2))), S("XCLC", pack(0, 0, 0u)), S("XCLW", pack(128.f))}), 0x2F1, ext_refs),
        grp("WRLD", 0x81, {S("WNAM", pack(0x80u)), S("PNAM", pack(h16(0x41)))}),
        grp("NAVI", 0x82, {S("NVMI", pack(0x310u, 0u))}),
    });
}
template <typename H, typename P> static const H &payload(const std::vector<P> &v, u64 key) {  // all zero when there is none
    static const H zero{};
    for (const auto &p : v) if (p.key == key) return *(const H *)p.bytes.data();
    return zero;
}
#define WHDR_ payload<OskWorldHeader>(t_world->world.payloads, osk_synth_key(OSK_ASSET_WORLD, 0x80, 0, 0))
#define WWAT_ payload<OskWaterHeader>(t_world->world.payloads, osk_water_table_key(0x80))
#define XCEL_ payload<OskCellHeader>(t_world->world.payloads, cell::exterior_cell_key(0x80, 0, 0))
#define ICEL_ payload<OskCellHeader>(t_world->interiors.payloads, cell::interior_cell_key(0x2F0))
#define IEXT_ payload<OskCellExtHeader>(t_world->interiors.payloads, cell::cell_ext_key(cell::interior_cell_key(0x2F0)))
#define NAV_ payload<OskNavHeader>(t_world->nav, osk_nav_cell_key(0, 0x2F0))
static world::WorldInfo winfo(u32 form_id) { for (const auto &w : t_world->worlds) if (w.form_id == form_id) return w; return {}; }
static cell::RefOut ref_(u32 form_id) { return t_world->refs[form_id].first; }
static cell::BaseInfo base_(u32 ref_form) { return t_world->refs[ref_form].second; }
static OskGrassType grass_type() { return t_world->grass.types.empty() ? OskGrassType{} : t_world->grass.types[0]; }
static OskNavFurn nfurn(u32 ref_form) {
    const OskNavHeader &h = NAV_;
    const OskNavFurn *f = (const OskNavFurn *)((const u8 *)&h + h.furn_offset);
    for (u32 i = 0; i < h.furn_count; i++) if (f[i].ref == ref_form) return f[i];
    return {};
}
template <typename R> static R nrow(u32 count, u32 offset) { return count ? *(const R *)((const u8 *)&NAV_ + offset) : R{}; }
static bool has_texture(const char *path) { return t_world->world.textures.count(path) != 0; }
static const world::LandQuad &quad() { return t_world->land.quad[0]; }
static const std::vector<Case> kWorld = {
    T("WRLD", "EDID", std::string(WHDR_.editor_id) == "TestWorld" && winfo(0x80).edid == "TestWorld"),
    T("WRLD", "FULL", winfo(0x80).name == "Test Land"),
    T("WRLD", "DNAM", WHDR_.default_land_height == -2048.f && WHDR_.default_water_height == -1024.f),
    T("WRLD", "NAM2", WWAT_.default_water_form_id == 0xA0),
    T("WRLD", "NAM3", WWAT_.lod_water_form_id == 0xA0),
    T("WRLD", "NAM4", WWAT_.lod_water_height == -512.f),
    T("WRLD", "DATA", WWAT_.flags == 1),
    T("WRLD", "WNAM", winfo(0x81).parent == 0x80),
    T("WRLD", "PNAM", winfo(0x81).use_parent == 0x41),
    T("CELL", "XCLC", XCEL_.form_id == 0x2F1 && winfo(0x80).cells == 1),
    T("CELL", "EDID", std::string(ICEL_.editor_id) == "CellTest"),
    T("CELL", "FULL", t_world->interiors.cells.size() == 1 && t_world->interiors.cells[0].name == "Test Hall"),
    T("CELL", "DATA", IEXT_.cell_data_flags == 3 && (ICEL_.flags & OSK_CELLF_HAS_WATER)),
    T("CELL", "XCLW", ICEL_.water_height == 64.f && XCEL_.water_height == 128.f),
    T("CELL", "XCWT", ICEL_.water_form_id == 0xA0 && IEXT_.water_form == 0xA0),
    T("CELL", "XCLL", ICEL_.ambient[0] == 1 && ICEL_.fog_far == 2000.f && IEXT_.lighting.dalc[0][0] == 50 && (IEXT_.lighting.source & OSK_LIGHTING_SRC_XCLL)),
    T("CELL", "LTMP", ICEL_.lighting_template == 0xC21),
    T("CELL", "XCAS", IEXT_.acoustic_space == 0xC22),
    T("CELL", "XCMO", IEXT_.music_type == 0xC23),
    T("CELL", "XCIM", IEXT_.image_space == 0xC24),
    T("CELL", "XEZN", IEXT_.encounter_zone == 0xC25),
    T("CELL", "XLCN", IEXT_.location == 0xC26),
    T("CELL", "XOWN", IEXT_.owner == 0xC27),
    T("REFR", "NAME", ref_(0x301).r.base_form_id == 0xB0),
    T("REFR", "DATA", ref_(0x301).r.pos[2] == 3.f && ref_(0x301).r.rot[2] == 0.5f),
    T("REFR", "XSCL", ref_(0x301).r.scale == 2.f),
    T("REFR", "XESP", ref_(0x301).enable_parent_form == 0x302 && ref_(0x301).enable_parent_flags == 1 && ICEL_.enable_parent_count == 1),
    T("REFR", "XRDS", ref_(0x302).light.radius == 236.f),
    T("REFR", "XLIG", ref_(0x302).light_ext.fov_offset == 5.f && ref_(0x302).light_ext.fade == 1.75f && ref_(0x302).light_ext.end_distance_cap == 600.f &&
                      ref_(0x302).light_ext.shadow_depth_bias == 0.25f),
    T("REFR", "XMRK", ref_(0x303).is_map_marker),
    T("REFR", "FULL", ref_(0x303).marker_name == "Whitetown"),
    T("REFR", "TNAM", ref_(0x303).marker_type == 3),
    T("REFR", "XTEL", ref_(0x305).tel_door == 0x306 && ref_(0x305).tel_pos[1] == 8.f && ref_(0x305).tel_rot[2] == 1.f && ref_(0x305).tel_flags == 1 && IEXT_.door_count == 2),
    T("REFR", "XLOC", ref_(0x305).lock_level == 75 && ref_(0x305).lock_key == 0xC01 && ref_(0x305).lock_flags == 4),
    T("REFR", "XLKR", ref_(0x305).linked_refs == std::vector<std::pair<u32, u32>>{{0xC02, 0xC03}}),
    T("REFR", "XRMR", ref_(0x307).has_room),
    T("REFR", "LNAM", ref_(0x307).room_lighting == 0xC04),
    T("REFR", "XLRM", ref_(0x307).linked_rooms == std::vector<u32>{0xC05}),
    T("REFR", "XPRM", ref_(0x307).prim_bounds[1] == 20.f && ref_(0x307).prim_type == 1),
    T("REFR", "XPOD", ref_(0x308).portal_from == 0xC06 && ref_(0x308).portal_to == 0xC07),
    T("REFR", "XMBO", ref_(0x308).mbo_bounds[2] == 6.f),
    T("REFR", "XOWN", nfurn(0x309).owner == 0xC08 && nfurn(0x309).flags == OSK_FURNF_OWNED),
    T("STAT", "MODL", base_(0x301).model == "meshes/arch/wall.nif" && XCEL_.mesh_count == 1),
    T("DOOR", "MODL", base_(0x305).model == "meshes/arch/door.nif"),
    T("MSTT", "MODL", base_(0x30C).model == "meshes/arch/wheel.nif"),
    T("ACTI", "MODL", base_(0x303).model == "meshes/water/plane.nif"),
    T("ACTI", "WNAM", base_(0x303).water == 0xA0),
    T("LIGH", "DATA", base_(0x302).light_radius == 256 && base_(0x302).light_time == -1 && base_(0x302).light_color[0] == 0x30 && base_(0x302).light_flags == 8 &&
                      base_(0x302).light_fov == 80.f && base_(0x302).light_movement_amp == 6.f),
    T("LIGH", "FNAM", base_(0x302).light_fade == 1.25f),
    T("LAND", "DATA", t_world->land.data_flags == 31),
    T("LAND", "VHGT", t_world->land.has_heights && t_world->land.heights[0] == 96.f),
    T("LAND", "VNML", t_world->land.has_normals && t_world->land.normals[4] == 5),
    T("LAND", "VCLR", t_world->land.has_colors && t_world->land.colors[5] == 8),
    T("LAND", "BTXT", quad().has_base && quad().base_ltex == 0xA3),
    T("LAND", "ATXT", quad().layers.size() == 1 && quad().layers[0].ltex == 0xA4),
    T("LAND", "VTXT", quad().layers.size() == 1 && quad().layers[0].opacity[7] == 0.5f && quad().layers[0].opacity[8] == 0.f),
    T("LTEX", "TNAM", has_texture("textures/landscape/rock.dds")),
    T("TXST", "TX00", has_texture("textures/landscape/rock.dds")),
    T("LTEX", "GNAM", t_world->grass.sets.size() == 1 && t_world->grass.sets[0].count == 1 && grass_type().form_id == 0xA2),
    T("GRAS", "EDID", std::string(grass_type().editor_id) == "GrasTest"),
    T("GRAS", "OBND", grass_type().bounds[0] == -9 && grass_type().bounds[5] == 9),
    T("GRAS", "MODL", grass_type().mesh_key == tex("meshes/landscape/grass.nif")),
    T("GRAS", "DATA", grass_type().density == 40 && grass_type().max_slope == 50 && grass_type().units_from_water == 30 && grass_type().water_mode == 2 &&
                      grass_type().position_range == 16.f && grass_type().wave_period == 7.f && grass_type().flags == 5),
    T("WATR", "EDID", std::string(t_world->water.editor_id) == "WaterTest"),
    T("WATR", "ANAM", t_world->water.opacity == 60),
    T("WATR", "FNAM", t_world->water.flags == OSK_WATERF_CAUSES_DAMAGE),
    T("WATR", "TNAM", t_world->water.material_form_id == 0xC11),
    T("WATR", "INAM", t_world->water.image_space_form_id == 0xC12),
    T("WATR", "DNAM", t_world->water.sun_specular_power == 100.f && t_world->water.fresnel == 0.25f && t_world->water.fog_above_far == 900.f &&
                      t_world->water.shallow_color[2] == 3 && t_world->water.noise_uv_scale[0] == 64.f && t_world->water.sun_sparkle_power == 11.f),
    T("WATR", "NAM0", t_world->water.linear_velocity[2] == 3.f),
    T("WATR", "NAM1", t_world->water.angular_velocity[0] == 4.f),
    T("WATR", "NAM2", t_world->water.noise_texture_key[0] == tex("textures/water/n1.dds")),
    T("WATR", "NAM3", t_world->water.noise_texture_key[1] == tex("textures/water/n2.dds")),
    T("WATR", "NAM4", t_world->water.noise_texture_key[2] == tex("textures/water/n3.dds")),
    T("NAVM", "NVNM", NAV_.mesh_count == 1 && NAV_.vert_count == 3 && NAV_.tri_count == 1 && nrow<OskNavLink>(NAV_.link_count, NAV_.links_offset).target_navm == 0xC3F &&
                      nrow<OskNavLink>(NAV_.link_count, NAV_.links_offset).src_edge == 1 && nrow<OskNavDoor>(NAV_.door_count, NAV_.doors_offset).door_ref == 0x305 &&
                      (nrow<OskNavTri>(NAV_.tri_count, NAV_.tris_offset).flags & OSK_NAVT_PREFERRED)),
    T("NAVI", "NVMI", t_world->nav_stats.navi_entries == 1),
    T("FURN", "EDID", nfurn(0x309).kind == OSK_FURN_CHAIR && nfurn(0x309).heading == 0.75f),
    T("FURN", "MODL", nfurn(0x30A).kind == OSK_FURN_BEDROLL),
    T("FURN", "KWDA", nfurn(0x30B).kind == OSK_FURN_GRINDSTONE),
    T("KYWD", "EDID", nfurn(0x30B).kind == OSK_FURN_GRINDSTONE),
};

int main(int argc, char **argv) {
    const auto t0 = std::chrono::steady_clock::now();
    std::vector<std::thread> threads;
    threads.emplace_back([] { run("items", items_plugin, kItems, convert_tables); });
    threads.emplace_back([] { run("actors", actors_plugin, kActors, convert_tables); });
    threads.emplace_back([] { run("magic", magic_plugin, kMagic, convert_tables); });
    threads.emplace_back([] { run("quests", quests_plugin, kQuests, convert_tables); });
    threads.emplace_back([] { run("placed", placed_plugin, kPlaced, convert_placed); });
    threads.emplace_back([] { run("ai", ai_plugin, kAi, convert_ai_tables); });
    threads.emplace_back([] { run("menus", ui_plugin, kUi, convert_ui_tables); });
    threads.emplace_back([] { run("environment", env_plugin, kEnv, convert_env); });
    threads.emplace_back([] { run("sound", sound_plugin, kSound, convert_sound); });
    threads.emplace_back([] { run("world", world_plugin, kWorld, convert_worlds); });
    for (auto &t : threads) t.join();
    for (const auto &p : g_built) {  // a fixture has no subrecord that nothing asserts
        g_checks++;
        if (g_pairs.count(p)) continue;
        g_fail++;
        std::printf("FAIL %s.%s is in a fixture but no case asserts it\n", esm::tag_str(p.first).c_str(), esm::tag_str(p.second).c_str());
    }
    if (argc > 1 && std::strcmp(argv[1], "--list") == 0) {
        for (const auto &p : g_pairs)
            std::printf("PAIR %s.%s\n", esm::tag_str(p.first).c_str(), esm::tag_str(p.second).c_str());
    }
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::printf("%zu subrecords decode-asserted, %d checks, %d failures, %.0f ms\n", g_pairs.size(), g_checks, g_fail, ms);
    return g_fail ? 1 : 0;
}
