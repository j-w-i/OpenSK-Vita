// Gameplay record tables. See records_convert.h and shared/include/osk/records.h.
#include "records_convert.h"
#include "anim_props.h"
#include "node_places.h"
#include "package_records.h"
#include "quest_records.h"
#include "dialogue_records.h"
#include "magic_records.h"
#include "subrec_records.h"

#include <osk/actor_values.h>
#include <osk/hash.h>
#include <osk/records_dobj.h>
#include <osk/records_ext.h>
#include <osk/records_magic.h>
#include <osk/records_parity.h>
#include <osk/pak.h>

#include <algorithm>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <functional>
#include <unordered_map>
#include <unordered_set>

namespace osk {
namespace rec {

using esm::Record;
using esm::RecordData;
using esm::Subrecord;
using esm::tag;

namespace {

void appendf(std::string &s, const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n > 0) s.append(buf, std::min<size_t>((size_t)n, sizeof buf - 1));
}
inline u32 rd32(const u8 *p) { u32 v; std::memcpy(&v, p, 4); return v; }
inline u16 rd16(const u8 *p) { u16 v; std::memcpy(&v, p, 2); return v; }
inline f32 rdf(const u8 *p) { f32 v; std::memcpy(&v, p, 4); return v; }
size_t align_up(size_t v, size_t a) { return (v + a - 1) & ~(a - 1); }
constexpr u32 fourcc(const char (&s)[5]) { return tag(s); }

class StrPool {
public:
    StrPool() { data_.push_back(0); }
    u32 add(const std::string &s) {
        if (s.empty()) return 0;
        auto it = idx_.find(s);
        if (it != idx_.end()) return it->second;
        u32 off = (u32)data_.size();
        data_.insert(data_.end(), s.begin(), s.end());
        data_.push_back(0);
        idx_[s] = off;
        return off;
    }
    const std::vector<char> &data() const { return data_; }

private:
    std::vector<char> data_;
    std::unordered_map<std::string, u32> idx_;
};

std::vector<u8> table_bytes(u32 type, u16 key_kind, std::vector<std::pair<u32, std::vector<u8>>> rows, u32 row_size,
                            const std::vector<u32> &lists) {
    std::stable_sort(rows.begin(), rows.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
    OskRecTableHeader h{};
    h.magic = OSK_RECORDS_MAGIC;
    h.version = OSK_RECORDS_VERSION;
    h.key_kind = key_kind;
    h.rec_type = type;
    h.count = (u32)rows.size();
    h.row_size = row_size;
    size_t off = align_up(sizeof h, 16);
    h.keys_offset = (u32)off;
    off = align_up(off + rows.size() * 4, 16);
    h.rows_offset = (u32)off;
    off = align_up(off + rows.size() * row_size, 16);
    h.lists_offset = (u32)off;
    h.lists_count = (u32)lists.size();
    off = align_up(off + lists.size() * 4, 16);
    std::vector<u8> b(off, 0);
    std::memcpy(b.data(), &h, sizeof h);
    for (size_t i = 0; i < rows.size(); i++) {
        std::memcpy(b.data() + h.keys_offset + i * 4, &rows[i].first, 4);
        std::memcpy(b.data() + h.rows_offset + i * row_size, rows[i].second.data(), row_size);
    }
    if (!lists.empty()) std::memcpy(b.data() + h.lists_offset, lists.data(), lists.size() * 4);
    return b;
}

std::vector<u8> pool_bytes(u32 type, const std::vector<char> &chars) {
    OskRecTableHeader h{};
    h.magic = OSK_RECORDS_MAGIC;
    h.version = OSK_RECORDS_VERSION;
    h.rec_type = type;
    h.count = (u32)chars.size();
    h.row_size = 1;
    h.rows_offset = (u32)align_up(sizeof h, 16);
    std::vector<u8> b(align_up(h.rows_offset + chars.size(), 16), 0);
    std::memcpy(b.data(), &h, sizeof h);
    std::memcpy(b.data() + h.rows_offset, chars.data(), chars.size());
    return b;
}

// One table under construction.
template <typename Row> struct Table {
    u32 type;
    u16 key_kind = OSK_REC_KEY_FORM_ID;
    std::vector<std::pair<u32, std::vector<u8>>> rows;
    std::vector<u32> lists;
    std::unordered_set<u32> keys;
    explicit Table(u32 t) : type(t) {}
    // entries = flattened u32s, width = u32s per entry
    OskRecList list(const std::vector<u32> &flat, u32 width) {
        OskRecList l{};
        if (flat.empty()) return l;
        l.count = (u32)(flat.size() / width);
        while (lists.size() % width) lists.push_back(0);  // keep entry alignment
        l.first = (u32)(lists.size() / width);
        lists.insert(lists.end(), flat.begin(), flat.end());
        return l;
    }
    bool add(u32 key, const Row &r) {
        if (!keys.insert(key).second) return false;
        std::vector<u8> b(sizeof(Row));
        std::memcpy(b.data(), &r, sizeof(Row));
        rows.emplace_back(key, std::move(b));
        return true;
    }
    world::Payload payload(const char *name) {
        world::Payload p;
        p.key = table_key(type);
        p.type = OSK_ASSET_RECORDS;
        p.bytes = table_bytes(type, key_kind, rows, sizeof(Row), lists);
        p.name = name;
        return p;
    }
};

struct Ctx {
    const esm::LoadOrder &lo;
    const esm::StringTables *st;
    const Options &opt;
    StrPool strp, edst, strl;
    std::set<std::string> archive;
    // validation
    struct RefStat { int total = 0, null_refs = 0, missing = 0; std::map<std::string, int> target_types; std::vector<std::string> samples; };
    std::map<std::string, RefStat> refs;            // by "TYPE.field"
    struct StrStat { int total = 0, empty_id = 0, missing = 0; std::vector<std::string> samples; };
    std::map<std::string, StrStat> strs;            // by "TYPE.SUB"
    struct PathStat { int total = 0, missing = 0; std::vector<std::string> samples; };
    std::map<std::string, PathStat> paths;
    std::vector<std::pair<u32, std::string>> edids;  // converted forms
    std::vector<std::pair<u32, u32>> fdir;
    u32 cur_type = 0;
    u32 cur_form = 0;

    Ctx(const esm::LoadOrder &l, const esm::StringTables *s, const Options &o) : lo(l), st(s), opt(o) {
        archive.insert(o.archive_files.begin(), o.archive_files.end());
    }

    std::string key_of(const char *field) const { return esm::tag_str(cur_type) + "." + field; }

    // Resolve + validate a form reference read from record r.
    u32 ref(const Record &r, u32 local, const char *field) {
        RefStat &s = refs[key_of(field)];
        s.total++;
        if (!local) { s.null_refs++; return 0; }
        u32 fid = lo.resolve(r.plugin, local);
        const Record *t = lo.winner(fid);
        if (!t || t->deleted()) {
            s.missing++;
            if (s.samples.size() < 5) {
                char b[64];
                std::snprintf(b, sizeof b, "0x%08X -> 0x%08X", cur_form, fid);
                s.samples.push_back(b);
            }
        } else {
            s.target_types[esm::tag_str(t->type)]++;
        }
        return fid;
    }
    std::string lstr(const Record &r, const RecordData &d, u32 sub) {
        const Subrecord *s = d.find(sub);
        if (!s) return {};
        StrStat &ss = strs[esm::tag_str(cur_type) + "." + esm::tag_str(sub)];
        ss.total++;
        const esm::Plugin &p = *lo.plugins()[r.plugin];
        if (!p.localized()) return std::string((const char *)s->data, strnlen((const char *)s->data, s->size));
        if (s->size < 4) { ss.missing++; return {}; }
        u32 id = rd32(s->data);
        if (!id) { ss.empty_id++; return {}; }
        std::string out;
        if (!st || !st->find(p.name, id, out)) {
            ss.missing++;
            if (ss.samples.size() < 5) {
                char b[80];
                std::snprintf(b, sizeof b, "0x%08X %s id %u (%s)", cur_form, esm::tag_str(sub).c_str(), id, p.name.c_str());
                ss.samples.push_back(b);
            }
            return {};
        }
        return out;
    }
    std::string asset(const std::string &raw, const char *root, const char *what) {
        if (raw.empty()) return {};
        std::string n = esm::normalize_asset_path(raw, root);
        if (!archive.empty()) {
            PathStat &ps = paths[what];
            ps.total++;
            if (!archive.count(n)) {
                ps.missing++;
                if (ps.samples.size() < 5) ps.samples.push_back(n);
            }
        }
        return n;
    }
    std::vector<u32> keywords(const Record &r, const RecordData &d) {
        std::vector<u32> v;
        if (const Subrecord *s = d.find(tag("KWDA")))
            for (u32 i = 0; i + 4 <= s->size; i += 4) v.push_back(ref(r, rd32(s->data + i), "KWDA"));
        return v;
    }
    u32 sub_ref(const Record &r, const RecordData &d, const char (&t)[5]) {
        const Subrecord *s = d.find(tag(t));
        if (!s || s->size < 4) return 0;
        return ref(r, rd32(s->data), t);
    }
    void item_common(const Record &r, const RecordData &d, OskRecItem &it, u32 model_sub = tag("MODL")) {
        it.name = strp.add(lstr(r, d, tag("FULL")));
        std::string m = asset(d.zstring(model_sub), "meshes/", "model");
        it.model = strp.add(m);
        it.model_key = m.empty() ? 0 : osk_path_key(m.c_str());
        if (const Subrecord *s = d.find(tag("DATA")); s && s->size >= 8) {
            std::memcpy(&it.value, s->data, 4);
            it.weight = r.form_id == 0xA ? 0.f : rdf(s->data + 4);  // lockpicks weigh something in Survival only
        }
    }
    void effects(const Record &r, const RecordData &d, std::vector<u32> &flat) {
        u32 mgef = 0;
        bool have = false;
        for (const auto &s : d.subs()) {
            if (s.type == tag("EFID") && s.size >= 4) { mgef = ref(r, rd32(s.data), "EFID"); have = true; }
            else if (s.type == tag("EFIT") && s.size >= 12 && have) {
                flat.push_back(mgef);
                flat.push_back(rd32(s.data));
                flat.push_back(rd32(s.data + 4));
                flat.push_back(rd32(s.data + 8));
                have = false;
            }
        }
    }
};

}  // namespace

bool convert_records(const esm::LoadOrder &lo, const esm::StringTables *st, const Options &opt, Result &out, std::string *err) {
    out = Result();
    Ctx c(lo, st, opt);
    std::string &rep = out.report;
    appendf(rep, "== OSK records conversion report ==\n");

    static const char *kTypes[] = {"GMST", "KYWD", "MOVT", "RACE", "NPC_", "WEAP", "ARMO", "MISC", "BOOK", "ALCH", "INGR",
                                   "KEYM", "AMMO", "SLGM", "CONT", "OTFT", "LVLI", "LVLN", "FACT", "CLAS", "AVIF",
                                   // records contract v1.6 (osk/records_ext.h)
                                   "SCRL", "LVSP", "CSTY", "ECZN", "SPGD", "ASPC", "REVB", "EQUP", "PERK",
                                   // records contract v1.7 (osk/records_parity.h)
                                   "RELA", "ASTP", "LCRT", "AACT", "BPTD", "DUAL", "EFSH", "RFCT", "ANIO", "CAMS", "CPTH",
                                   "FSTP", "FSTS", "EYES", "SPEL"};
    std::unordered_map<u32, std::vector<const Record *>> by_type;
    for (const char *t : kTypes) by_type[tag(*(const char(*)[5])t)];
    int deleted = 0;
    for (const Record &r : lo.records()) {
        auto it = by_type.find(r.type);
        if (it == by_type.end() || lo.winner(r.form_id) != &r) continue;
        if (r.deleted()) { deleted++; continue; }
        it->second.push_back(&r);
    }
    appendf(rep, "deleted winning records skipped: %d\n", deleted);

    auto each = [&](const char (&t)[5], const std::function<void(const Record &, const RecordData &, const std::string &)> &fn) {
        c.cur_type = tag(t);
        RecordData d;
        int read_fail = 0;
        for (const Record *r : by_type[tag(t)]) {
            if (!lo.read(*r, d)) { read_fail++; continue; }
            c.cur_form = r->form_id;
            std::string edid = d.zstring(tag("EDID"));
            fn(*r, d, edid);
        }
        if (read_fail) appendf(rep, "  %s: %d records failed to read\n", t, read_fail);
    };
    auto note = [&](const Record &r, const std::string &edid) {
        c.edids.emplace_back(r.form_id, edid);
        c.fdir.emplace_back(r.form_id, r.type);
    };

    // ---- GMST ----
    Table<OskRecGmst> gmst(fourcc("GMST"));
    gmst.key_kind = OSK_REC_KEY_EDID_HASH;
    int gmst_collisions = 0, gmst_bad = 0;
    std::map<char, int> gmst_types;
    each("GMST", [&](const Record &r, const RecordData &d, const std::string &edid) {
        OskRecGmst g{};
        g.form_id = r.form_id;
        g.name = c.strp.add(edid);
        char t = edid.empty() ? 0 : (char)std::tolower((unsigned char)edid[0]);
        const Subrecord *s = d.find(tag("DATA"));
        if (!s || s->size < 4 || (t != 'f' && t != 'i' && t != 's' && t != 'b' && t != 'u')) { gmst_bad++; return; }
        g.type = (u8)(t == 'u' ? 'i' : t);
        if (t == 's') g.v.s = c.strp.add(c.lstr(r, d, tag("DATA")));
        else std::memcpy(&g.v, s->data, 4);
        gmst_types[(char)g.type]++;
        if (!gmst.add(osk_rec_edid_hash(edid.c_str()), g)) gmst_collisions++;
        note(r, edid);
    });

    // ---- KYWD ----
    Table<OskRecKywd> kywd(fourcc("KYWD"));
    each("KYWD", [&](const Record &r, const RecordData &, const std::string &edid) {
        OskRecKywd k{};
        k.edid = c.strp.add(edid);
        kywd.add(r.form_id, k);
        note(r, edid);
    });

    // ---- MOVT ----
    Table<OskRecMovt> movt(fourcc("MOVT"));
    each("MOVT", [&](const Record &r, const RecordData &d, const std::string &edid) {
        OskRecMovt m{};
        m.name = c.strp.add(d.zstring(tag("MNAM")));
        if (const Subrecord *s = d.find(tag("SPED")))
            for (u32 i = 0; i < 11 && (i + 1) * 4 <= s->size; i++) m.speed[i] = rdf(s->data + i * 4);
        if (const Subrecord *s = d.find(tag("INAM")))
            for (u32 i = 0; i < 3 && (i + 1) * 4 <= s->size; i++) m.anim_change[i] = rdf(s->data + i * 4);
        movt.add(r.form_id, m);
        note(r, edid);
    });

    // ---- RACE ----
    Table<OskRecRace> race(fourcc("RACE"));
    each("RACE", [&](const Record &r, const RecordData &d, const std::string &edid) {
        OskRecRace x{};
        x.name = c.strp.add(c.lstr(r, d, tag("FULL")));
        if (const Subrecord *s = d.find(tag("DATA")); s && s->size >= 104) {
            const u8 *p = s->data;
            std::memcpy(x.skill_boosts, p, 14);
            x.height[0] = rdf(p + 16); x.height[1] = rdf(p + 20);
            x.weight[0] = rdf(p + 24); x.weight[1] = rdf(p + 28);
            x.flags = rd32(p + 32);
            x.start_health = rdf(p + 36); x.start_magicka = rdf(p + 40); x.start_stamina = rdf(p + 44);
            x.carry_weight = rdf(p + 48); x.mass = rdf(p + 52);
            x.accel = rdf(p + 56); x.decel = rdf(p + 60);
            x.size = rd32(p + 64);
            x.regen_health = rdf(p + 84); x.regen_magicka = rdf(p + 88); x.regen_stamina = rdf(p + 92);
            x.unarmed_damage = rdf(p + 96); x.unarmed_reach = rdf(p + 100);
        }
        static const char *mv[6] = {"WKMV", "RNMV", "SWMV", "FLMV", "SNMV", "SPMV"};
        for (int i = 0; i < 6; i++) x.movt[i] = c.sub_ref(r, d, *(const char(*)[5])mv[i]);
        x.skin = c.sub_ref(r, d, "WNAM");
        x.armor_race = c.sub_ref(r, d, "RNAM");
        if (const Subrecord *s = d.find(tag("VTCK")); s && s->size >= 8) {
            x.voice[0] = c.ref(r, rd32(s->data), "VTCK");
            x.voice[1] = c.ref(r, rd32(s->data + 4), "VTCK");
        }
        // Skeletons: the first ANAM after the first MNAM (male) / FNAM (female) marker.
        int state = -1;
        bool got[2] = {false, false};
        for (const auto &s : d.subs()) {
            if (s.type == tag("MNAM")) state = 0;
            else if (s.type == tag("FNAM")) state = 1;
            else if (s.type == tag("ANAM") && state >= 0 && !got[state]) {
                std::string p = c.asset(std::string((const char *)s.data, strnlen((const char *)s.data, s.size)), "meshes/", "skeleton");
                x.skeleton[state] = c.strp.add(p);
                x.skeleton_key[state] = p.empty() ? 0 : osk_path_key(p.c_str());
                got[state] = true;
            } else if (s.type == tag("NAM0")) break;  // head data section starts; later MNAM/FNAM are head markers
        }
        x.keywords = race.list(c.keywords(r, d), 1);
        std::vector<u32> sp;
        for (const auto &s : d.subs()) if (s.type == tag("SPLO") && s.size >= 4) sp.push_back(c.ref(r, rd32(s.data), "SPLO"));
        x.spells = race.list(sp, 1);
        race.add(r.form_id, x);
        note(r, edid);
    });

    // ---- NPC_ ----
    Table<OskRecNpc> npc(fourcc("NPC_"));
    Table<OskRecAggro> agro(fourcc("AGRO"));
    int npc_face_checked = 0, npc_face_found = 0;
    each("NPC_", [&](const Record &r, const RecordData &d, const std::string &edid) {
        OskRecNpc n{};
        n.name = c.strp.add(c.lstr(r, d, tag("FULL")));
        n.short_name = c.strp.add(c.lstr(r, d, tag("SHRT")));
        n.race = c.sub_ref(r, d, "RNAM");
        n.klass = c.sub_ref(r, d, "CNAM");
        if (const Subrecord *s = d.find(tag("ACBS")); s && s->size >= 24) {
            const u8 *p = s->data;
            n.acbs_flags = rd32(p);
            n.magicka_offset = (s16)rd16(p + 4);
            n.stamina_offset = (s16)rd16(p + 6);
            n.level = (s16)rd16(p + 8);
            n.calc_min_level = rd16(p + 10);
            n.calc_max_level = rd16(p + 12);
            n.speed_mult = rd16(p + 14);
            n.disposition_base = (s16)rd16(p + 16);
            n.template_flags = rd16(p + 18);
            n.health_offset = (s16)rd16(p + 20);
            n.bleedout_override = rd16(p + 22);
        }
        n.template_form = c.sub_ref(r, d, "TPLT");
        n.voice = c.sub_ref(r, d, "VTCK");
        n.outfit = c.sub_ref(r, d, "DOFT");
        n.sleep_outfit = c.sub_ref(r, d, "SOFT");
        n.combat_style = c.sub_ref(r, d, "ZNAM");
        n.skin = c.sub_ref(r, d, "WNAM");
        n.death_item = c.sub_ref(r, d, "INAM");
        n.crime_faction = c.sub_ref(r, d, "CRIF");
        n.hair_color = c.sub_ref(r, d, "HCLF");
        n.face_texture_set = c.sub_ref(r, d, "FTST");
        n.default_package_list = c.sub_ref(r, d, "DPLT");
        d.get(tag("NAM6"), n.height);
        d.get(tag("NAM7"), n.weight);
        if (const Subrecord *s = d.find(tag("DNAM")); s && s->size >= 42) {
            std::memcpy(n.skill_values, s->data, 18);
            std::memcpy(n.skill_offsets, s->data + 18, 18);
            n.health = rd16(s->data + 36);
            n.magicka = rd16(s->data + 38);
            n.stamina = rd16(s->data + 40);
        }
        if (const Subrecord *s = d.find(tag("AIDT")); s && s->size >= 8) {
            std::memcpy(n.ai, s->data, 8);
            if (s->size >= 20) { // aggro radii: warn @8, warn/attack @12, attack @16
                const u32 aggro = rd32(s->data + 12) ? rd32(s->data + 12) : rd32(s->data + 16) ? rd32(s->data + 16) : rd32(s->data + 8);
                n.aggro_radius = (u16)std::min<u32>(aggro, 0xFFFFu);
                if (n.ai[6] & 1) {
                    auto ring = [&](u32 at) { return (u16)std::min<u32>(rd32(s->data + at), 0xFFFFu); };
                    agro.add(r.form_id, OskRecAggro{ring(8), ring(12), ring(16), 0});
                }
            }
        }
        std::vector<u32> fac, pk, inv, sp, hp, perks;
        for (const auto &s : d.subs()) {
            if (s.type == tag("SNAM") && s.size >= 5) { fac.push_back(c.ref(r, rd32(s.data), "SNAM")); fac.push_back((u32)(s32)(s8)s.data[4]); }
            else if (s.type == tag("PKID") && s.size >= 4) pk.push_back(c.ref(r, rd32(s.data), "PKID"));
            else if (s.type == tag("CNTO") && s.size >= 8) { inv.push_back(c.ref(r, rd32(s.data), "CNTO")); inv.push_back(rd32(s.data + 4)); }
            else if (s.type == tag("SPLO") && s.size >= 4) sp.push_back(c.ref(r, rd32(s.data), "SPLO"));
            else if (s.type == tag("PNAM") && s.size >= 4) hp.push_back(c.ref(r, rd32(s.data), "PNAM"));
            else if (s.type == tag("PRKR") && s.size >= 5) { perks.push_back(c.ref(r, rd32(s.data), "PRKR")); perks.push_back(s.data[4]); }
        }
        n.factions = npc.list(fac, 2);
        n.packages = npc.list(pk, 1);
        n.inventory = npc.list(inv, 2);
        n.spells = npc.list(sp, 1);
        n.keywords = npc.list(c.keywords(r, d), 1);
        n.head_parts = npc.list(hp, 1);
        n.perks = npc.list(perks, 2);
        // FaceGen data: named after the defining master and the file-local id (the game's convention).
        u32 owner = r.form_id >> 24;
        if (owner < lo.plugins().size()) {
            std::string pl = lo.plugins()[owner]->name;
            for (auto &ch : pl) ch = (char)std::tolower((unsigned char)ch);
            char g[160], t[160];
            std::snprintf(g, sizeof g, "meshes/actors/character/facegendata/facegeom/%s/%08x.nif", pl.c_str(), r.form_id & 0xFFFFFFu);
            std::snprintf(t, sizeof t, "textures/actors/character/facegendata/facetint/%s/%08x.dds", pl.c_str(), r.form_id & 0xFFFFFFu);
            if (!c.archive.empty()) {
                npc_face_checked++;
                if (c.archive.count(g)) npc_face_found++;
                else g[0] = 0;  // only store paths that exist (template/creature NPCs have none)
                if (!c.archive.count(t)) t[0] = 0;
            }
            n.face_geom = c.strp.add(g);
            n.face_tint = c.strp.add(t);
            n.face_geom_key = g[0] ? osk_path_key(g) : 0;
            n.face_tint_key = t[0] ? osk_path_key(t) : 0;
        }
        npc.add(r.form_id, n);
        note(r, edid);
    });

    // ---- items ----
    Table<OskRecWeap> weap(fourcc("WEAP"));
    each("WEAP", [&](const Record &r, const RecordData &d, const std::string &edid) {
        OskRecWeap w{};
        c.item_common(r, d, w.item);
        w.item.keywords = weap.list(c.keywords(r, d), 1);
        if (const Subrecord *s = d.find(tag("DATA")); s && s->size >= 10) w.damage = rd16(s->data + 8);
        if (const Subrecord *s = d.find(tag("DNAM")); s && s->size >= 100) {
            const u8 *p = s->data;
            w.anim_type = p[0];
            w.speed = rdf(p + 4);
            w.reach = rdf(p + 8);
            w.flags = rd16(p + 12);
            w.range_min = rdf(p + 28);
            w.range_max = rdf(p + 32);
            w.skill = (s32)rd32(p + 76);
            w.stagger = rdf(p + 96);
        }
        if (const Subrecord *s = d.find(tag("CRDT")); s && s->size >= 8) {
            w.crit_damage = rd16(s->data);
            w.crit_mult = rdf(s->data + 4);
        }
        if (const Subrecord *s = d.find(tag("VNAM")); s && s->size >= 4) w.sound_level = (u8)(rd32(s->data) % 4 + 1);
        w.enchantment = c.sub_ref(r, d, "EITM");
        w.template_form = c.sub_ref(r, d, "CNAM");
        w.equip_type = c.sub_ref(r, d, "ETYP");
        weap.add(r.form_id, w);
        note(r, edid);
    });
    Table<OskRecArmo> armo(fourcc("ARMO"));
    each("ARMO", [&](const Record &r, const RecordData &d, const std::string &edid) {
        OskRecArmo a{};
        c.item_common(r, d, a.item, tag("MOD2"));
        a.item.keywords = armo.list(c.keywords(r, d), 1);
        std::string fm = c.asset(d.zstring(tag("MOD4")), "meshes/", "model");
        a.female_model = c.strp.add(fm);
        a.female_model_key = fm.empty() ? 0 : osk_path_key(fm.c_str());
        s32 dn = 0;
        if (d.get(tag("DNAM"), dn)) a.armor_rating = (f32)dn / 100.f;
        if (const Subrecord *s = d.find(tag("BODT")); s && s->size >= 4) {
            a.biped_flags = rd32(s->data);
            if (s->size >= 12) a.armor_type = rd32(s->data + 8);
            if (s->size >= 5 && s->data[4] & 0x10) a.flags = OSK_RARMO_NOT_PLAYABLE;
        } else if (const Subrecord *s2 = d.find(tag("BOD2")); s2 && s2->size >= 8) {
            a.biped_flags = rd32(s2->data);
            a.armor_type = rd32(s2->data + 4);
            // BOD2 has no place for "not for the player": the record's own flag (Dragonborn, the Special Edition).
            if (r.flags & 0x4) a.flags = OSK_RARMO_NOT_PLAYABLE;
        }
        a.race = c.sub_ref(r, d, "RNAM");
        a.enchantment = c.sub_ref(r, d, "EITM");
        a.template_form = c.sub_ref(r, d, "TNAM");
        std::vector<u32> ad;
        for (const auto &s : d.subs()) if (s.type == tag("MODL") && s.size >= 4) ad.push_back(c.ref(r, rd32(s.data), "MODL(ARMA)"));
        a.addons = armo.list(ad, 1);
        armo.add(r.form_id, a);
        note(r, edid);
    });
    Table<OskRecAmmo> ammo(fourcc("AMMO"));
    each("AMMO", [&](const Record &r, const RecordData &d, const std::string &edid) {
        OskRecAmmo a{};
        c.item_common(r, d, a.item);
        a.item.value = 0;
        a.item.weight = 0;
        a.item.keywords = ammo.list(c.keywords(r, d), 1);
        if (const Subrecord *s = d.find(tag("DATA")); s && s->size >= 16) {
            a.projectile = c.ref(r, rd32(s->data), "DATA.projectile");
            a.flags = rd32(s->data + 4);
            a.damage = rdf(s->data + 8);
            a.item.value = (s32)rd32(s->data + 12);
        }
        ammo.add(r.form_id, a);
        note(r, edid);
    });
    Table<OskRecMisc> misc(fourcc("MISC"));
    Table<OskRecItem> keym(fourcc("KEYM"));
    each("MISC", [&](const Record &r, const RecordData &d, const std::string &edid) {
        OskRecMisc it{};
        c.item_common(r, d, it.item);
        it.item.keywords = misc.list(c.keywords(r, d), 1);
        // Not for the player by the record's own flag: the 539 parts of Hearthfire's houses, which its recipes count in the bag.
        if (r.flags & 0x4) it.flags = OSK_RMISC_NOT_PLAYABLE;
        misc.add(r.form_id, it);
        note(r, edid);
    });
    each("KEYM", [&](const Record &r, const RecordData &d, const std::string &edid) {
        OskRecItem it{};
        c.item_common(r, d, it);
        it.keywords = keym.list(c.keywords(r, d), 1);
        keym.add(r.form_id, it);
        note(r, edid);
    });
    Table<OskRecBook> book(fourcc("BOOK"));
    each("BOOK", [&](const Record &r, const RecordData &d, const std::string &edid) {
        OskRecBook b{};
        c.item_common(r, d, b.item);
        b.item.keywords = book.list(c.keywords(r, d), 1);
        if (const Subrecord *s = d.find(tag("DATA")); s && s->size >= 16) {
            b.flags = s->data[0];
            b.type = s->data[1];
            b.teaches = rd32(s->data + 4);
            if (b.flags & 0x4) b.teaches = c.ref(r, b.teaches, "DATA.spell");
            std::memcpy(&b.item.value, s->data + 8, 4);
            b.item.weight = rdf(s->data + 12);
        }
        if (opt.book_text) b.text = c.strl.add(c.lstr(r, d, tag("DESC")));
        book.add(r.form_id, b);
        note(r, edid);
    });
    Table<OskRecAlch> alch(fourcc("ALCH"));
    each("ALCH", [&](const Record &r, const RecordData &d, const std::string &edid) {
        OskRecAlch a{};
        c.item_common(r, d, a.item);
        a.item.keywords = alch.list(c.keywords(r, d), 1);
        a.item.value = 0;
        a.item.weight = 0;
        if (const Subrecord *s = d.find(tag("DATA")); s && s->size >= 4) a.item.weight = rdf(s->data);
        if (const Subrecord *s = d.find(tag("ENIT")); s && s->size >= 20) {
            std::memcpy(&a.item.value, s->data, 4);
            a.flags = rd32(s->data + 4);
            a.addiction = c.ref(r, rd32(s->data + 8), "ENIT.addiction");
            a.addiction_chance = rdf(s->data + 12);
            a.sound_consume = c.ref(r, rd32(s->data + 16), "ENIT.sound");
        }
        std::vector<u32> fx;
        c.effects(r, d, fx);
        a.effects = alch.list(fx, 4);
        alch.add(r.form_id, a);
        note(r, edid);
    });
    Table<OskRecIngr> ingr(fourcc("INGR"));
    each("INGR", [&](const Record &r, const RecordData &d, const std::string &edid) {
        OskRecIngr g{};
        c.item_common(r, d, g.item);
        g.item.keywords = ingr.list(c.keywords(r, d), 1);
        if (const Subrecord *s = d.find(tag("ENIT")); s && s->size >= 8) {
            std::memcpy(&g.ingredient_value, s->data, 4);
            g.flags = rd32(s->data + 4);
        }
        std::vector<u32> fx;
        c.effects(r, d, fx);
        g.effects = ingr.list(fx, 4);
        ingr.add(r.form_id, g);
        note(r, edid);
    });
    Table<OskRecSlgm> slgm(fourcc("SLGM"));
    each("SLGM", [&](const Record &r, const RecordData &d, const std::string &edid) {
        OskRecSlgm g{};
        c.item_common(r, d, g.item);
        g.item.keywords = slgm.list(c.keywords(r, d), 1);
        if (const Subrecord *s = d.find(tag("SOUL")); s && s->size >= 1) g.soul = s->data[0];
        if (const Subrecord *s = d.find(tag("SLCP")); s && s->size >= 1) g.capacity = s->data[0];
        g.linked_filled = c.sub_ref(r, d, "NAM0");
        slgm.add(r.form_id, g);
        note(r, edid);
    });

    // ---- containers / outfits / levelled lists ----
    Table<OskRecCont> cont(fourcc("CONT"));
    each("CONT", [&](const Record &r, const RecordData &d, const std::string &edid) {
        OskRecCont x{};
        x.name = c.strp.add(c.lstr(r, d, tag("FULL")));
        std::string m = c.asset(d.zstring(tag("MODL")), "meshes/", "model");
        x.model = c.strp.add(m);
        x.model_key = m.empty() ? 0 : osk_path_key(m.c_str());
        if (const Subrecord *s = d.find(tag("DATA")); s && s->size >= 5) {
            x.flags = s->data[0];
            x.weight = rdf(s->data + 1);
        }
        std::vector<u32> inv;
        for (const auto &s : d.subs())
            if (s.type == tag("CNTO") && s.size >= 8) { inv.push_back(c.ref(r, rd32(s.data), "CNTO")); inv.push_back(rd32(s.data + 4)); }
        x.items = cont.list(inv, 2);
        cont.add(r.form_id, x);
        note(r, edid);
    });
    Table<OskRecOtft> otft(fourcc("OTFT"));
    each("OTFT", [&](const Record &r, const RecordData &d, const std::string &edid) {
        OskRecOtft o{};
        std::vector<u32> v;
        if (const Subrecord *s = d.find(tag("INAM")))
            for (u32 i = 0; i + 4 <= s->size; i += 4) v.push_back(c.ref(r, rd32(s->data + i), "INAM"));
        o.items = otft.list(v, 1);
        otft.add(r.form_id, o);
        note(r, edid);
    });
    Table<OskRecLvl> lvli(fourcc("LVLI")), lvln(fourcc("LVLN"));
    auto lvl = [&](Table<OskRecLvl> &t, const Record &r, const RecordData &d, const std::string &edid) {
        OskRecLvl l{};
        if (const Subrecord *s = d.find(tag("LVLD")); s && s->size >= 1) l.chance_none = s->data[0];
        if (const Subrecord *s = d.find(tag("LVLF")); s && s->size >= 1) l.flags = s->data[0];
        l.global = c.sub_ref(r, d, "LVLG");
        std::vector<u32> e;
        for (const auto &s : d.subs())
            if (s.type == tag("LVLO") && s.size >= 10) {
                e.push_back(rd16(s.data));
                e.push_back(c.ref(r, rd32(s.data + 4), "LVLO"));
                e.push_back(rd16(s.data + 8));
            }
        l.entries = t.list(e, 3);
        t.add(r.form_id, l);
        note(r, edid);
    };
    each("LVLI", [&](const Record &r, const RecordData &d, const std::string &e) { lvl(lvli, r, d, e); });
    each("LVLN", [&](const Record &r, const RecordData &d, const std::string &e) { lvl(lvln, r, d, e); });

    // ---- factions / classes ----
    Table<OskRecFact> fact(fourcc("FACT"));
    each("FACT", [&](const Record &r, const RecordData &d, const std::string &edid) {
        OskRecFact f{};
        f.name = c.strp.add(c.lstr(r, d, tag("FULL")));
        d.get(tag("DATA"), f.flags);
        std::vector<u32> rel;
        for (const auto &s : d.subs())
            if (s.type == tag("XNAM") && s.size >= 12) {
                rel.push_back(c.ref(r, rd32(s.data), "XNAM"));
                rel.push_back(rd32(s.data + 4));
                rel.push_back(rd32(s.data + 8));
            }
        f.relations = fact.list(rel, 3);
        f.jail_marker = c.sub_ref(r, d, "JAIL");
        f.stolen_goods = c.sub_ref(r, d, "STOL");
        f.vendor_list = c.sub_ref(r, d, "VEND");
        if (const Subrecord *s = d.find(tag("CRVA")); s && s->size >= 12) {
            const u8 *p = s->data;
            f.crime_arrest = p[0];
            f.crime_attack_on_sight = p[1];
            f.crime_murder = rd16(p + 2);
            f.crime_assault = rd16(p + 4);
            f.crime_trespass = rd16(p + 6);
            f.crime_pickpocket = rd16(p + 8);
            if (s->size >= 16) f.crime_steal_mult = rdf(p + 12);
            if (s->size >= 20) { f.crime_escape = rd16(p + 16); f.crime_werewolf = rd16(p + 18); }
        }
        fact.add(r.form_id, f);
        note(r, edid);
    });
    Table<OskRecClas> clas(fourcc("CLAS"));
    each("CLAS", [&](const Record &r, const RecordData &d, const std::string &edid) {
        OskRecClas k{};
        k.name = c.strp.add(c.lstr(r, d, tag("FULL")));
        if (const Subrecord *s = d.find(tag("DATA")); s && s->size >= 36) {
            const u8 *p = s->data;
            k.teaches = (s8)p[4];
            k.max_training = p[5];
            std::memcpy(k.skill_weights, p + 6, 18);
            k.bleedout = rdf(p + 24);
            k.voice_points = rd32(p + 28);
            k.health_weight = p[32];
            k.magicka_weight = p[33];
            k.stamina_weight = p[34];
            k.flags = p[35];
        }
        clas.add(r.form_id, k);
        note(r, edid);
    });

    // ---- AVIF (T-SKILLS): skill use / improve curves, keyed by actor value index ----
    Table<OskRecAvif> avif(fourcc("AVIF"));
    avif.key_kind = OSK_REC_KEY_AV_INDEX;
    int avif_skipped = 0;
    std::string avif_rep;
    each("AVIF", [&](const Record &r, const RecordData &d, const std::string &edid) {
        const Subrecord *s = d.find(tag("AVSK"));
        if (!s || s->size < 16) { avif_skipped++; return; }
        int av = edid.size() > 2 && (edid[0] == 'A' || edid[0] == 'a') && (edid[1] == 'V' || edid[1] == 'v') ? osk_av_index(edid.c_str() + 2) : -1;
        if (av < 0) { appendf(avif_rep, "  AVIF %08X %s: AVSK but no actor value index (skipped)\n", r.form_id, edid.c_str()); return; }
        OskRecAvif a{};
        a.form_id = r.form_id;
        std::string full = c.lstr(r, d, tag("FULL"));
        a.name = c.strp.add(full);
        a.edid = c.strp.add(edid);
        a.use_mult = rdf(s->data);
        a.use_offset = rdf(s->data + 4);
        a.improve_mult = rdf(s->data + 8);
        a.improve_offset = rdf(s->data + 12);
        if (!avif.add((u32)av, a)) { appendf(avif_rep, "  AVIF %08X %s: duplicate index %d\n", r.form_id, edid.c_str(), av); return; }
        appendf(avif_rep, "  AV %2d %-16s %08X %-14s use %g + %g, improve %g * L^c + %g\n", av, edid.c_str(), r.form_id,
                full.c_str(), (double)a.use_mult, (double)a.use_offset, (double)a.improve_mult, (double)a.improve_offset);
    });
    appendf(rep, "AVIF (T-SKILLS): %zu skills with AVSK, %d without\n", avif.rows.size(), avif_skipped);
    rep += avif_rep;

    // ---- quests, globals, script-relevant refs, locations (Q1, quest_records.cpp) ----
    std::vector<world::Payload> quest_payloads;
    QuestSink qs;
    {
        qs.strp = [&](const std::string &x) { return c.strp.add(x); };
        qs.strl = [&](const std::string &x) { return c.strl.add(x); };
        qs.lstr = [&](const Record &r, const Subrecord &s) -> std::string {
            const esm::Plugin &p = *lo.plugins()[r.plugin];
            if (!p.localized()) return std::string((const char *)s.data, strnlen((const char *)s.data, s.size));
            std::string o;
            if (s.size >= 4 && rd32(s.data) && st) st->find(p.name, rd32(s.data), o);
            return o;
        };
        qs.ref = [&](const Record &r, u32 local, const char *field) { return c.ref(r, local, field); };
        qs.set_cur = [&](u32 type, u32 form) { c.cur_type = type; c.cur_form = form; };
        qs.note = [&](const Record &r, const std::string &edid) { note(r, edid); };
        convert_quest_tables(lo, qs, quest_payloads, out.counts, rep);
        // Q2: conditions, dialogue, scenes, story manager (dialogue_records.cpp)
        DialogueOptions dop;
        dop.archive_files = &opt.archive_files;
        convert_dialogue_tables(lo, qs, dop, quest_payloads, out.counts, rep);
        // M1: spells, magic effects, enchantments, shouts, projectiles, lights, art objects, explosions (magic_records.cpp)
        convert_magic_tables(lo, qs, quest_payloads, out.counts, rep);
    }

    // ---- records contract v1.6 (osk/records_ext.h): scrolls, leveled spells, combat styles, encounter zones,
    // precipitation geometry, acoustic spaces + reverb, equip slots, perk entry points. Converted after the quest /
    // magic tables so the editor ids registered before keep their EDHX collision winners. ----
    auto spit = [&](const Record &r, const RecordData &d, u32 &base_cost, u32 &flags, u8 &type, u8 &cast_type, u8 &delivery,
                    f32 &charge, f32 &dur, f32 &range, u32 &perk) {
        const Subrecord *x = d.find(tag("SPIT"));
        if (!x || x->size < 36) return;
        const u8 *p = x->data;
        base_cost = rd32(p);
        flags = rd32(p + 4);
        type = (u8)rd32(p + 8);
        charge = rdf(p + 12);
        cast_type = (u8)rd32(p + 16);
        delivery = (u8)rd32(p + 20);
        dur = rdf(p + 24);
        range = rdf(p + 28);
        perk = c.ref(r, rd32(p + 32), "SPIT.perk");
    };
    Table<OskRecScrl> scrl(fourcc("SCRL"));
    each("SCRL", [&](const Record &r, const RecordData &d, const std::string &edid) {
        OskRecScrl x{};
        c.item_common(r, d, x.item);
        x.item.keywords = scrl.list(c.keywords(r, d), 1);
        spit(r, d, x.base_cost, x.flags, x.type, x.cast_type, x.delivery, x.charge_time, x.cast_duration, x.range, x.half_cost_perk);
        x.equip_type = c.sub_ref(r, d, "ETYP");
        x.menu_object = c.sub_ref(r, d, "MDOB");
        x.desc = c.strp.add(c.lstr(r, d, tag("DESC")));
        std::vector<u32> fx;
        c.effects(r, d, fx);
        x.effects = scrl.list(fx, 4);
        // conditioned effects: a CTDA after an effect's EFIT (before the next EFID)
        u32 n = 0;
        bool in_eff = false;
        for (const auto &s : d.subs()) {
            if (s.type == tag("EFID")) in_eff = false;
            else if (s.type == tag("EFIT")) { n++; in_eff = true; }
            else if (s.type == tag("CTDA") && in_eff && n >= 1 && n <= 32) x.cond_mask |= 1u << (n - 1);
        }
        scrl.add(r.form_id, x);
        note(r, edid);
    });
    Table<OskRecLvsp> lvsp(fourcc("LVSP"));
    each("LVSP", [&](const Record &r, const RecordData &d, const std::string &e) { lvl(lvsp, r, d, e); });

    Table<OskRecCsty> csty(fourcc("CSTY"));
    each("CSTY", [&](const Record &r, const RecordData &d, const std::string &edid) {
        OskRecCsty x{};
        auto floats = [&](const char (&t)[5], f32 *dst, u32 n) {
            if (const Subrecord *s = d.find(tag(t)))
                for (u32 i = 0; i < n && (i + 1) * 4 <= s->size; i++) dst[i] = rdf(s->data + i * 4);
        };
        f32 gd[10] = {};
        floats("CSGD", gd, 10);
        x.offensive_mult = gd[0]; x.defensive_mult = gd[1]; x.group_offensive_mult = gd[2];
        x.equip_melee = gd[3]; x.equip_magic = gd[4]; x.equip_ranged = gd[5]; x.equip_shout = gd[6];
        x.equip_unarmed = gd[7]; x.equip_staff = gd[8]; x.avoid_threat_chance = gd[9];
        floats("CSMD", x.melee, OSK_CSTY_MELEE_COUNT);
        f32 cr[4] = {};
        floats("CSCR", cr, 4);
        x.close_circle_mult = cr[0]; x.close_fallback_mult = cr[1]; x.close_flank_distance = cr[2]; x.close_stalk_time = cr[3];
        floats("CSLR", &x.long_range_strafe_mult, 1);
        floats("CSFL", x.flight, OSK_CSTY_FLIGHT_COUNT);
        d.get(tag("DATA"), x.flags);
        csty.add(r.form_id, x);
        note(r, edid);
    });

    Table<OskRecEczn> eczn(fourcc("ECZN"));
    each("ECZN", [&](const Record &r, const RecordData &d, const std::string &edid) {
        OskRecEczn x{};
        if (const Subrecord *s = d.find(tag("DATA")); s && s->size >= 8) {
            x.owner = c.ref(r, rd32(s->data), "DATA.owner");
            x.location = c.ref(r, rd32(s->data + 4), "DATA.location");
            if (s->size >= 9) x.rank = (s8)s->data[8];
            if (s->size >= 10) x.min_level = s->data[9];
            if (s->size >= 11) x.flags = s->data[10];
            if (s->size >= 12) x.max_level = s->data[11];
        }
        eczn.add(r.form_id, x);
        note(r, edid);
    });

    Table<OskRecSpgd> spgd(fourcc("SPGD"));
    each("SPGD", [&](const Record &r, const RecordData &d, const std::string &edid) {
        OskRecSpgd x{};
        if (const Subrecord *s = d.find(tag("DATA")); s && s->size >= 40) {
            const u8 *p = s->data;
            x.gravity_velocity = rdf(p); x.rotation_velocity = rdf(p + 4);
            x.particle_size_x = rdf(p + 8); x.particle_size_y = rdf(p + 12);
            x.center_offset_min = rdf(p + 16); x.center_offset_max = rdf(p + 20);
            x.initial_rotation = rdf(p + 24);
            x.subtex_x = rd32(p + 28); x.subtex_y = rd32(p + 32); x.type = rd32(p + 36);
            if (s->size >= 44) x.box_size = rd32(p + 40);
            if (s->size >= 48) x.density = rdf(p + 44);
        }
        std::string t = c.asset(d.zstring(tag("ICON")), "textures/", "texture");
        x.texture = c.strp.add(t);
        x.texture_key = t.empty() ? 0 : osk_path_key(t.c_str());
        spgd.add(r.form_id, x);
        note(r, edid);
    });

    Table<OskRecAspc> aspc(fourcc("ASPC"));
    each("ASPC", [&](const Record &r, const RecordData &d, const std::string &edid) {
        OskRecAspc x{};
        x.ambient_sound = c.sub_ref(r, d, "SNAM");
        x.region = c.sub_ref(r, d, "RDAT");
        x.reverb = c.sub_ref(r, d, "BNAM");
        aspc.add(r.form_id, x);
        note(r, edid);
    });
    Table<OskRecRevb> revb(fourcc("REVB"));
    each("REVB", [&](const Record &r, const RecordData &d, const std::string &edid) {
        OskRecRevb x{};
        if (const Subrecord *s = d.find(tag("DATA")); s && s->size >= 13) {
            const u8 *p = s->data;
            x.decay_time_ms = rd16(p);
            x.hf_reference_hz = rd16(p + 2);
            x.room_filter = (s8)p[4];
            x.room_hf_filter = (s8)p[5];
            x.reflect_gain = (s8)p[6];
            x.reverb_gain = (s8)p[7];
            x.hf_ratio = (f32)p[8] / 100.f;
            x.reflect_delay_ms = p[9];
            x.reverb_delay_ms = p[10];
            x.diffusion = p[11];
            x.density = p[12];
        }
        revb.add(r.form_id, x);
        note(r, edid);
    });

    Table<OskRecEqup> equp(fourcc("EQUP"));
    each("EQUP", [&](const Record &r, const RecordData &d, const std::string &edid) {
        OskRecEqup x{};
        d.get(tag("DATA"), x.flags);
        std::vector<u32> par;
        if (const Subrecord *s = d.find(tag("PNAM")))
            for (u32 i = 0; i + 4 <= s->size; i += 4) par.push_back(c.ref(r, rd32(s->data + i), "PNAM"));
        x.parents = equp.list(par, 1);
        equp.add(r.form_id, x);
        note(r, edid);
    });

    // PERK entry points ('PRKE', keyed by the PERK; its EDID / FDIR stay with ui_records.osk's 'PERK' table, so no
    // note() here: FDIR must name a table of this pak).
    // localized string of one specific subrecord occurrence (EPF2 / EPFD repeat per entry)
    auto lstr_at = [&](const Record &r, const Subrecord &s) -> std::string {
        const esm::Plugin &pl = *lo.plugins()[r.plugin];
        if (!pl.localized()) return std::string((const char *)s.data, strnlen((const char *)s.data, s.size));
        std::string o;
        if (s.size >= 4 && rd32(s.data) && st) st->find(pl.name, rd32(s.data), o);
        return o;
    };
    Table<OskRecPerkEntries> prke(fourcc("PRKE"));
    int prke_entries = 0, prke_conds = 0;
    each("PERK", [&](const Record &r, const RecordData &d, const std::string &) {
        OskRecPerkEntries x{};
        std::vector<OskRecPerkEntry> ents;
        std::vector<OskRecPerkCond> conds;
        std::vector<OskRecCond> pconds;
        if (const Subrecord *s = d.find(tag("DATA")); s && s->size >= 4) x.data = rd32(s->data);
        x.next_perk = c.sub_ref(r, d, "NNAM");
        OskRecPerkEntry *e = nullptr;
        bool data_done = false;
        s32 tab = -1;
        for (const auto &s : d.subs()) {
            const u32 t = s.type;
            if (t == tag("PRKE") && s.size >= 3) {
                OskRecPerkEntry n{};
                n.type = s.data[0];
                n.rank = s.data[1];
                n.priority = s.data[2];
                ents.push_back(n);
                e = &ents.back();
                e->cond_first = (u16)conds.size();
                data_done = false;
                tab = -1;
            } else if (!e) {
                if (t == tag("CTDA")) {
                    OskRecCond cd;
                    if (ctda_to_cond(lo, r, s, cd)) pconds.push_back(cd);
                }
            } else if (t == tag("PRKF")) {
                e = nullptr;
            } else if (t == tag("DATA") && !data_done) {
                data_done = true;
                if (e->type == OSK_PERK_ENTRY_QUEST && s.size >= 4) {
                    e->form = c.ref(r, rd32(s.data), "PRKE.quest");
                    if (s.size >= 5) e->stage_or_flags = s.data[4];
                } else if (e->type == OSK_PERK_ENTRY_ABILITY && s.size >= 4) {
                    e->form = c.ref(r, rd32(s.data), "PRKE.ability");
                } else if (e->type == OSK_PERK_ENTRY_POINT && s.size >= 3) {
                    e->entry_point = s.data[0];
                    e->function = s.data[1];
                    e->cond_tabs = s.data[2];
                }
            } else if (t == tag("PRKC") && s.size >= 1) {
                tab = (s8)s.data[0];
            } else if (t == tag("CTDA")) {
                OskRecPerkCond pc{};
                pc.tab = (u32)(tab < 0 ? 0 : tab);
                if (ctda_to_cond(lo, r, s, pc.cond)) { conds.push_back(pc); e->cond_count++; }
            } else if (t == tag("EPFT") && s.size >= 1) {
                e->param_type = s.data[0];
            } else if (t == tag("EPF2")) {
                e->label = c.strp.add(lstr_at(r, s));
            } else if (t == tag("EPF3") && s.size >= 2) {
                e->stage_or_flags = rd16(s.data);
                if (s.size >= 4) e->value[1] = (f32)rd16(s.data + 2); /* an activate choice's script fragment */
            } else if (t == tag("EPFD")) {
                switch (e->param_type) {
                case OSK_PERK_PARAM_FLOAT: if (s.size >= 4) e->value[0] = rdf(s.data); break;
                case OSK_PERK_PARAM_FLOAT2: if (s.size >= 8) { e->value[0] = rdf(s.data); e->value[1] = rdf(s.data + 4); } break;
                case OSK_PERK_PARAM_LVLI:
                case OSK_PERK_PARAM_CHOICE:
                case OSK_PERK_PARAM_SPEL: if (s.size >= 4) e->form = c.ref(r, rd32(s.data), "EPFD"); break;
                case OSK_PERK_PARAM_TEXT:
                    e->label = c.strp.add(std::string((const char *)s.data, strnlen((const char *)s.data, s.size)));
                    break;
                case OSK_PERK_PARAM_LSTRING: e->label = c.strp.add(lstr_at(r, s)); break;
                default: if (s.size >= 4) e->form = rd32(s.data); break;
                }
            }
        }
        if (ents.empty() && pconds.empty()) return;
        std::vector<u32> fe(ents.size() * 8), fc(conds.size() * 9), fp(pconds.size() * 8);
        if (!ents.empty()) std::memcpy(fe.data(), ents.data(), fe.size() * 4);
        if (!conds.empty()) std::memcpy(fc.data(), conds.data(), fc.size() * 4);
        if (!pconds.empty()) std::memcpy(fp.data(), pconds.data(), fp.size() * 4);
        x.entries = prke.list(fe, 8);
        x.conds = prke.list(fc, 9);
        x.perk_conds = prke.list(fp, 8);
        prke.add(r.form_id, x);
        prke_entries += (int)ents.size();
        prke_conds += (int)conds.size();
    });
    appendf(rep, "\nrecords v1.6: SCRL %zu, LVSP %zu, CSTY %zu, ECZN %zu, SPGD %zu, ASPC %zu, REVB %zu, EQUP %zu, PRKE %zu perks "
                 "(%d entries, %d entry conditions)\n",
            scrl.rows.size(), lvsp.rows.size(), csty.rows.size(), eczn.rows.size(), spgd.rows.size(), aspc.rows.size(),
            revb.rows.size(), equp.rows.size(), prke.rows.size(), prke_entries, prke_conds);

    // ---- records contract v1.7 (osk/records_parity.h, osk/records_dobj.h): relationships, association / location
    // reference types, actions, body parts, dual cast data, effect shaders, visual effects, animated objects, camera
    // shots and paths, footsteps, eyes, faction vendor / crime extras, diseases, default objects. After every older
    // table: their strings and editor ids keep their offsets and EDHX winners, so the older payloads do not change. ----
    auto model_of = [&](const RecordData &d, OskRecStr &str, u64 &key) {
        std::string m = c.asset(d.zstring(tag("MODL")), "meshes/", "model");
        str = c.strp.add(m);
        key = m.empty() ? 0 : osk_path_key(m.c_str());
    };
    auto texture_of = [&](const RecordData &d, const char (&sub)[5], OskRecStr &str, u64 &key) {
        std::string m = c.asset(d.zstring(tag(sub)), "textures/", "texture");
        str = c.strp.add(m);
        key = m.empty() ? 0 : osk_path_key(m.c_str());
    };
    auto flat_of = [](const auto &v) {
        std::vector<u32> f(v.size() * sizeof(v[0]) / 4);
        if (!v.empty()) std::memcpy(f.data(), v.data(), f.size() * 4);
        return f;
    };

    Table<OskRecRela> rela(fourcc("RELA"));
    std::map<u32, std::vector<OskRecRelxEntry>> rel_by_npc;
    each("RELA", [&](const Record &r, const RecordData &d, const std::string &edid) {
        const Subrecord *s = d.find(tag("DATA"));
        if (!s || s->size < 16) return;
        OskRecRela x{};
        x.parent = c.ref(r, rd32(s->data), "DATA.parent");
        x.child = c.ref(r, rd32(s->data + 4), "DATA.child");
        x.rank = rd16(s->data + 8);
        x.unknown = s->data[10];
        x.flags = s->data[11];
        x.association = c.ref(r, rd32(s->data + 12), "DATA.association");
        if (!rela.add(r.form_id, x)) return;
        note(r, edid);
        for (int k = 0; k < 2; k++) {
            OskRecRelxEntry e{};
            e.other = k ? x.parent : x.child;
            e.rela = r.form_id;
            e.rank = x.rank;
            e.flags = x.flags;
            e.is_parent = (u8)(k == 0);
            e.association = x.association;
            const u32 me = k ? x.child : x.parent;
            if (me && e.other) rel_by_npc[me].push_back(e);
        }
    });
    Table<OskRecRelx> relx(fourcc("RELX"));
    for (auto &kv : rel_by_npc) {
        std::stable_sort(kv.second.begin(), kv.second.end(), [](const auto &a, const auto &b) { return a.other < b.other; });
        OskRecRelx x{};
        x.entries = relx.list(flat_of(kv.second), 4);
        relx.add(kv.first, x);
    }

    Table<OskRecAstp> astp(fourcc("ASTP"));
    each("ASTP", [&](const Record &r, const RecordData &d, const std::string &edid) {
        OskRecAstp x{};
        x.male_parent = c.strp.add(d.zstring(tag("MPRT")));
        x.female_parent = c.strp.add(d.zstring(tag("FPRT")));
        x.male_child = c.strp.add(d.zstring(tag("MCHT")));
        x.female_child = c.strp.add(d.zstring(tag("FCHT")));
        d.get(tag("DATA"), x.flags);
        astp.add(r.form_id, x);
        note(r, edid);
    });

    Table<OskRecLcrt> lcrt(fourcc("LCRT")), aact(fourcc("AACT"));
    auto coloured = [&](Table<OskRecLcrt> &t, const Record &r, const RecordData &d, const std::string &edid) {
        OskRecLcrt x{};
        x.edid = c.strp.add(edid);
        d.get(tag("CNAM"), x.color);
        t.add(r.form_id, x);
        note(r, edid);
    };
    each("LCRT", [&](const Record &r, const RecordData &d, const std::string &e) { coloured(lcrt, r, d, e); });
    each("AACT", [&](const Record &r, const RecordData &d, const std::string &e) { coloured(aact, r, d, e); });

    Table<OskRecBptd> bptd(fourcc("BPTD"));
    int bptd_parts = 0;
    each("BPTD", [&](const Record &r, const RecordData &d, const std::string &edid) {
        OskRecBptd x{};
        model_of(d, x.model, x.model_key);
        std::vector<OskRecBodyPart> parts;
        // BPTN starts a part; a part without one (seen in old plugins) starts at its BPNN
        bool open = false, has_node = false;
        auto begin = [&] { parts.push_back(OskRecBodyPart{}); parts.back().actor_value = -1; open = true; has_node = false; };
        for (const auto &s : d.subs()) {
            const std::string z((const char *)s.data, strnlen((const char *)s.data, s.size));
            if (s.type == tag("BPTN")) { begin(); parts.back().name = c.strp.add(lstr_at(r, s)); continue; }
            if (s.type == tag("BPNN") && (!open || has_node)) begin();
            if (!open) continue;
            OskRecBodyPart &p = parts.back();
            if (s.type == tag("BPNN")) { p.node = c.strp.add(z); has_node = true; }
            else if (s.type == tag("BPNT")) p.target_node = c.strp.add(z);
            else if (s.type == tag("BPNI")) p.ik_start_node = c.strp.add(z);
            else if (s.type == tag("NAM1")) p.limb_model = c.strp.add(z.empty() ? z : esm::normalize_asset_path(z, "meshes/"));
            else if (s.type == tag("NAM4")) p.gore_bone = c.strp.add(z);
            else if (s.type == tag("BPND") && s.size >= 84) {
                const u8 *q = s.data;
                p.damage_mult = rdf(q);
                p.flags = q[4];
                p.part_type = q[5];
                p.health_percent = q[6];
                p.actor_value = (s8)q[7];
                p.hit_chance = q[8];
                p.explodable_chance = q[9];
                p.explodable_debris_count = rd16(q + 10);
                p.explodable_debris = c.ref(r, rd32(q + 12), "BPND.debris");
                p.explodable_explosion = c.ref(r, rd32(q + 16), "BPND.explosion");
                p.tracking_max_angle = rdf(q + 20);
                p.explodable_debris_scale = rdf(q + 24);
                p.severable_debris_count = (s32)rd32(q + 28);
                p.severable_debris = c.ref(r, rd32(q + 32), "BPND.debris");
                p.severable_explosion = c.ref(r, rd32(q + 36), "BPND.explosion");
                p.severable_debris_scale = rdf(q + 40);
                for (int k = 0; k < 3; k++) p.gore_pos[k] = rdf(q + 44 + k * 4), p.gore_rot[k] = rdf(q + 56 + k * 4);
                p.severable_impact = c.ref(r, rd32(q + 68), "BPND.impact");
                p.explodable_impact = c.ref(r, rd32(q + 72), "BPND.impact");
                p.severable_decals = q[76];
                p.explodable_decals = q[77];
                p.limb_scale = rdf(q + 80);
            }
        }
        bptd_parts += (int)parts.size();
        x.parts = bptd.list(flat_of(parts), sizeof(OskRecBodyPart) / 4);
        bptd.add(r.form_id, x);
        note(r, edid);
    });

    Table<OskRecDual> dual(fourcc("DUAL"));
    each("DUAL", [&](const Record &r, const RecordData &d, const std::string &edid) {
        const Subrecord *s = d.find(tag("DATA"));
        if (!s || s->size < 24) return;
        OskRecDual x{};
        x.projectile = c.ref(r, rd32(s->data), "DATA.projectile");
        x.explosion = c.ref(r, rd32(s->data + 4), "DATA.explosion");
        x.effect_shader = c.ref(r, rd32(s->data + 8), "DATA.shader");
        x.hit_effect_art = c.ref(r, rd32(s->data + 12), "DATA.art");
        x.impact_set = c.ref(r, rd32(s->data + 16), "DATA.impact");
        x.inherit_scale = rd32(s->data + 20);
        dual.add(r.form_id, x);
        note(r, edid);
    });

    Table<OskRecEfsh> efsh(fourcc("EFSH"));
    each("EFSH", [&](const Record &r, const RecordData &d, const std::string &edid) {
        OskRecEfsh x{};
        texture_of(d, "ICON", x.texture[OSK_EFSH_TEX_FILL], x.texture_key[OSK_EFSH_TEX_FILL]);
        texture_of(d, "ICO2", x.texture[OSK_EFSH_TEX_PARTICLE], x.texture_key[OSK_EFSH_TEX_PARTICLE]);
        texture_of(d, "NAM7", x.texture[OSK_EFSH_TEX_HOLES], x.texture_key[OSK_EFSH_TEX_HOLES]);
        texture_of(d, "NAM8", x.texture[OSK_EFSH_TEX_MEMBRANE_PALETTE], x.texture_key[OSK_EFSH_TEX_MEMBRANE_PALETTE]);
        texture_of(d, "NAM9", x.texture[OSK_EFSH_TEX_PARTICLE_PALETTE], x.texture_key[OSK_EFSH_TEX_PARTICLE_PALETTE]);
        if (const Subrecord *s = d.find(tag("DATA"))) {
            x.data_size = s->size;
            std::memcpy(&x.d, s->data, std::min<size_t>(s->size, sizeof x.d));
            x.d.addon_models = c.ref(r, x.d.addon_models, "DATA.debris");
            x.d.ambient_sound = c.ref(r, x.d.ambient_sound, "DATA.sound");
        }
        efsh.add(r.form_id, x);
        note(r, edid);
    });

    Table<OskRecRfct> rfct(fourcc("RFCT"));
    each("RFCT", [&](const Record &r, const RecordData &d, const std::string &edid) {
        const Subrecord *s = d.find(tag("DATA"));
        if (!s || s->size < 12) return;
        OskRecRfct x{};
        x.art = c.ref(r, rd32(s->data), "DATA.art");
        x.shader = c.ref(r, rd32(s->data + 4), "DATA.shader");
        x.flags = rd32(s->data + 8);
        rfct.add(r.form_id, x);
        note(r, edid);
    });

    Table<OskRecAnio> anio(fourcc("ANIO"));
    std::map<std::string, std::string> anio_models;  // editor id -> NIF
    each("ANIO", [&](const Record &r, const RecordData &d, const std::string &edid) {
        OskRecAnio x{};
        model_of(d, x.model, x.model_key);
        x.unload_event = c.strp.add(d.zstring(tag("BNAM")));
        anio.add(r.form_id, x);
        anio_models[edid] = d.zstring(tag("MODL"));
        note(r, edid);
    });

    Table<OskRecCams> cams(fourcc("CAMS"));
    each("CAMS", [&](const Record &r, const RecordData &d, const std::string &edid) {
        OskRecCams x{};
        model_of(d, x.model, x.model_key);
        x.image_space = c.sub_ref(r, d, "MNAM");
        if (const Subrecord *s = d.find(tag("DATA")); s && s->size >= 40) {
            std::memcpy(&x.action, s->data, std::min<u32>(s->size, 44)); // action .. near_distance: DATA's own order
            x.data_size = s->size;
        }
        cams.add(r.form_id, x);
        note(r, edid);
    });

    Table<OskRecCpth> cpth(fourcc("CPTH"));
    each("CPTH", [&](const Record &r, const RecordData &d, const std::string &edid) {
        OskRecCpth x{};
        std::vector<u32> shots;
        std::vector<OskRecCond> conds;
        for (const auto &s : d.subs()) {
            OskRecCond cd;
            if (s.type == tag("CTDA") && ctda_to_cond(lo, r, s, cd)) conds.push_back(cd);
            else if (s.type == tag("SNAM") && s.size >= 4) shots.push_back(c.ref(r, rd32(s.data), "SNAM"));
            else if (s.type == tag("ANAM") && s.size >= 8) {
                x.parent = c.ref(r, rd32(s.data), "ANAM.parent");
                x.previous = c.ref(r, rd32(s.data + 4), "ANAM.previous");
            } else if (s.type == tag("DATA") && s.size >= 1) x.zoom = s.data[0];
        }
        x.shots = cpth.list(shots, 1);
        x.conds = cpth.list(flat_of(conds), 8);
        cpth.add(r.form_id, x);
        note(r, edid);
    });

    Table<OskRecFstp> fstp(fourcc("FSTP"));
    each("FSTP", [&](const Record &r, const RecordData &d, const std::string &edid) {
        OskRecFstp x{};
        x.impact_set = c.sub_ref(r, d, "DATA");
        x.tag = c.strp.add(d.zstring(tag("ANAM")));
        fstp.add(r.form_id, x);
        note(r, edid);
    });
    Table<OskRecFsts> fsts(fourcc("FSTS"));
    each("FSTS", [&](const Record &r, const RecordData &d, const std::string &edid) {
        OskRecFsts x{};
        const Subrecord *n = d.find(tag("XCNT")), *s = d.find(tag("DATA"));
        u32 at = 0;
        for (u32 k = 0; n && s && k < OSK_FSTS_COUNT && (k + 1) * 4 <= n->size; k++) {
            std::vector<u32> v;
            for (u32 i = rd32(n->data + k * 4); i-- > 0 && at + 4 <= s->size; at += 4) v.push_back(c.ref(r, rd32(s->data + at), "DATA"));
            x.set[k] = fsts.list(v, 1);
        }
        fsts.add(r.form_id, x);
        note(r, edid);
    });

    Table<OskRecEyes> eyes(fourcc("EYES"));
    each("EYES", [&](const Record &r, const RecordData &d, const std::string &edid) {
        OskRecEyes x{};
        x.name = c.strp.add(c.lstr(r, d, tag("FULL")));
        texture_of(d, "ICON", x.texture, x.texture_key);
        if (const Subrecord *s = d.find(tag("DATA")); s && s->size >= 1) x.flags = s->data[0];
        eyes.add(r.form_id, x);
        note(r, edid);
    });

    // FACT extras ('FACX'); the EDID / FDIR entries stay with the 'FACT' table
    Table<OskRecFacx> facx(fourcc("FACX"));
    int facx_vendors = 0;
    each("FACT", [&](const Record &r, const RecordData &d, const std::string &) {
        OskRecFacx x{};
        d.get(tag("DATA"), x.flags);
        x.merchant_chest = c.sub_ref(r, d, "VENC");
        if (const Record *b = x.merchant_chest ? lo.winner(x.merchant_chest) : nullptr) {
            RecordData bd;
            if (lo.read(*b, bd))
                if (const Subrecord *s = bd.find(tag("NAME")); s && s->size >= 4) x.merchant_base = lo.resolve(b->plugin, rd32(s->data));
        }
        x.vendor_list = c.sub_ref(r, d, "VEND");
        if (const Subrecord *s = d.find(tag("VENV")); s && s->size >= 12) {
            x.start_hour = rd16(s->data);
            x.end_hour = rd16(s->data + 2);
            x.radius = rd16(s->data + 4);
            x.unused6 = rd16(s->data + 6);
            x.buys_stolen = s->data[8];
            x.not_sell_buy = s->data[9];
            x.unused10 = s->data[10];
            x.has_venv = 1;
        }
        if (const Subrecord *s = d.find(tag("PLVD")); s && s->size >= 12) {
            x.loc_type = rd32(s->data);
            const u32 raw = rd32(s->data + 4);
            const bool is_form = x.loc_type == OSK_PLVD_NEAR_REF || x.loc_type == OSK_PLVD_IN_CELL || x.loc_type == OSK_PLVD_OBJECT_ID ||
                                 x.loc_type == OSK_PLVD_NEAR_LINKED_REF;
            x.loc_form = is_form ? c.ref(r, raw, "PLVD") : raw;
            x.loc_radius = rd32(s->data + 8);
        }
        x.jail_marker = c.sub_ref(r, d, "JAIL");
        x.wait_marker = c.sub_ref(r, d, "WAIT");
        x.stolen_chest = c.sub_ref(r, d, "STOL");
        x.player_chest = c.sub_ref(r, d, "PLCN");
        x.crime_group = c.sub_ref(r, d, "CRGR");
        x.jail_outfit = c.sub_ref(r, d, "JOUT");
        if (const Subrecord *s = d.find(tag("CRVA")); s && s->size >= 12) {
            const u8 *p = s->data;
            x.arrest = p[0];
            x.attack_on_sight = p[1];
            x.murder = rd16(p + 2);
            x.assault = rd16(p + 4);
            x.trespass = rd16(p + 6);
            x.pickpocket = rd16(p + 8);
            x.crva_unknown = rd16(p + 10);
            if (s->size >= 16) x.steal_mult = rdf(p + 12);
            if (s->size >= 20) { x.escape = rd16(p + 16); x.werewolf = rd16(p + 18); }
            x.crva_size = s->size;
        }
        std::vector<OskRecFacxRank> ranks;
        std::vector<OskRecCond> conds;
        for (const auto &s : d.subs()) {
            OskRecCond cd;
            if (s.type == tag("RNAM") && s.size >= 4) { ranks.push_back(OskRecFacxRank{}); ranks.back().rank = rd32(s.data); }
            else if (s.type == tag("MNAM") && !ranks.empty()) ranks.back().male_title = c.strp.add(lstr_at(r, s));
            else if (s.type == tag("FNAM") && !ranks.empty()) ranks.back().female_title = c.strp.add(lstr_at(r, s));
            else if (s.type == tag("CTDA") && ctda_to_cond(lo, r, s, cd)) conds.push_back(cd);
        }
        x.ranks = facx.list(flat_of(ranks), 4);
        x.conds = facx.list(flat_of(conds), 8);
        facx_vendors += x.merchant_chest != 0;
        facx.add(r.form_id, x);
    });

    // diseases ('DISE'); the SPEL rows, EDID and FDIR entries come from magic_records.cpp
    Table<OskRecDise> dise(fourcc("DISE"));
    each("SPEL", [&](const Record &r, const RecordData &d, const std::string &) {
        const Subrecord *sp = d.find(tag("SPIT"));
        if (!sp || sp->size < 36 || rd32(sp->data + 8) != OSK_SPEL_DISEASE) return;
        OskRecDise x{};
        x.name = c.strp.add(c.lstr(r, d, tag("FULL")));
        x.desc = c.strp.add(c.lstr(r, d, tag("DESC")));
        x.base_cost = rd32(sp->data);
        x.flags = rd32(sp->data + 4);
        x.charge_time = rdf(sp->data + 12);
        x.cast_type = (u8)rd32(sp->data + 16);
        x.delivery = (u8)rd32(sp->data + 20);
        std::vector<OskRecDiseEffect> fx;
        std::vector<OskRecCond> conds;
        for (const auto &s : d.subs()) {
            OskRecCond cd;
            if (s.type == tag("EFID") && s.size >= 4) {
                OskRecDiseEffect e{};
                e.mgef = c.ref(r, rd32(s.data), "EFID");
                e.actor_value = e.second_av = -1;
                e.cond_first = (u32)conds.size();
                RecordData md;
                const Record *m = lo.winner(e.mgef);
                if (const Subrecord *q = m && lo.read(*m, md) ? md.find(tag("DATA")) : nullptr; q && q->size >= 92) {
                    e.mgef_flags = rd32(q->data);
                    e.second_av_weight = rdf(q->data + 60);
                    e.archetype = rd32(q->data + 64);
                    e.actor_value = (s32)rd32(q->data + 68);
                    e.second_av = (s32)rd32(q->data + 88);
                }
                fx.push_back(e);
            } else if (fx.empty()) continue;
            else if (s.type == tag("EFIT") && s.size >= 12) {
                fx.back().magnitude = rdf(s.data);
                fx.back().area = rd32(s.data + 4);
                fx.back().duration = rd32(s.data + 8);
            } else if (s.type == tag("CTDA") && ctda_to_cond(lo, r, s, cd)) { conds.push_back(cd); fx.back().cond_count++; }
        }
        x.effects = dise.list(flat_of(fx), sizeof(OskRecDiseEffect) / 4);
        x.conds = dise.list(flat_of(conds), 8);
        dise.add(r.form_id, x);
    });

    // default objects: every version of the record, load order: each plugin overrides the tags it names
    Table<OskRecDobj> dobj(fourcc("DOBJ"));
    dobj.key_kind = OSK_REC_KEY_DOBJ_SLOT;
    {
        static const u32 kTags[OSK_DOBJ_COUNT] = {
#define OSK_DOBJ_TAG_(slot, id, name, a, b, cc, dd, type, form) OSK_FOURCC(a, b, cc, dd),
            OSK_DOBJ_LIST(OSK_DOBJ_TAG_)
#undef OSK_DOBJ_TAG_
        };
        std::unordered_map<u32, u32> slot_of;
        for (u32 i = 0; i < OSK_DOBJ_COUNT; i++) slot_of[kTags[i]] = i;
        std::vector<OskRecDobj> rows(OSK_DOBJ_COUNT);
        for (u32 i = 0; i < OSK_DOBJ_COUNT; i++) rows[i].tag = kTags[i];
        int versions = 0, filled = 0;
        std::string unknown;
        c.cur_type = tag("DOBJ");
        for (const Record &r : lo.records()) {
            RecordData d;
            if (r.type != tag("DOBJ") || r.deleted() || !lo.read(r, d)) continue;
            c.cur_form = r.form_id;
            versions++;
            for (const auto &s : d.subs()) {
                if (s.type != tag("DNAM")) continue;
                for (u32 i = 0; i + 8 <= s.size; i += 8) {
                    const u32 t = rd32(s.data + i), f = rd32(s.data + i + 4);
                    if (!t || !f) continue; // the files are padded with empty pairs
                    auto it = slot_of.find(t);
                    if (it == slot_of.end()) { unknown += " " + esm::tag_str(t); continue; }
                    rows[it->second].form = c.ref(r, f, "DNAM");
                }
            }
        }
        if (versions)
            for (u32 i = 0; i < OSK_DOBJ_COUNT; i++) { dobj.add(i, rows[i]); filled += rows[i].form != 0; }
        appendf(rep, "\nDOBJ: %d versions merged, %d of %d slots filled, unknown tags:%s\n", versions, filled, OSK_DOBJ_COUNT,
                unknown.empty() ? " none" : unknown.c_str());
    }
    appendf(rep, "records v1.7: RELA %zu (RELX %zu npcs), ASTP %zu, LCRT %zu, AACT %zu, BPTD %zu (%d parts), DUAL %zu, EFSH %zu, "
                 "RFCT %zu, ANIO %zu, CAMS %zu, CPTH %zu, FSTP %zu, FSTS %zu, EYES %zu, FACX %zu (%d merchants), DISE %zu\n",
            rela.rows.size(), relx.rows.size(), astp.rows.size(), lcrt.rows.size(), aact.rows.size(), bptd.rows.size(), bptd_parts,
            dual.rows.size(), efsh.rows.size(), rfct.rows.size(), anio.rows.size(), cams.rows.size(), cpth.rows.size(),
            fstp.rows.size(), fsts.rows.size(), eyes.rows.size(), facx.rows.size(), facx_vendors, dise.rows.size());

    // ---- records contract v1.8 (osk/records_subrec.h): attack data of races and actors, dialogue views, then the
    // subrecords no other table carries (subrec_records.cpp). Last, so nothing older moves. ----
    Table<OskRecAtkd> atkd(fourcc("ATKD"));
    int atkd_attacks = 0;
    auto attacks = [&](const Record &r, const RecordData &d, const std::string &) {
        std::vector<OskRecAttack> v;
        for (const auto &s : d.subs()) {
            if (s.type == tag("ATKD") && s.size >= 44) {
                OskRecAttack a{};
                std::memcpy(&a, s.data, 44);
                a.spell = c.ref(r, a.spell, "ATKD.spell");
                a.attack_type = c.ref(r, a.attack_type, "ATKD.type");
                v.push_back(a);
            } else if (s.type == tag("ATKE") && !v.empty() && !v.back().event) {
                v.back().event = c.strp.add(std::string((const char *)s.data, strnlen((const char *)s.data, s.size)));
            }
        }
        OskRecAtkd x{};
        if (r.type == tag("NPC_")) x.attack_race = c.sub_ref(r, d, "ATKR");
        if (v.empty() && !x.attack_race) return;
        x.attacks = atkd.list(flat_of(v), sizeof(OskRecAttack) / 4);
        atkd.add(r.form_id, x);
        atkd_attacks += (int)v.size();
    };
    each("RACE", attacks);
    each("NPC_", attacks);
    appendf(rep, "ATKD: %zu races and actors, %d attacks\n", atkd.rows.size(), atkd_attacks);
    std::vector<world::Payload> subrec_payloads;
    convert_dialogue_views(lo, qs, subrec_payloads, out.counts, rep);
    convert_subrecord_tables(lo, qs, subrec_payloads, out.counts, rep);

    // ---- BTYP: what the placed bases are that no table above has (FDIR names tables of this pak) ----
    Table<u32> btyp(fourcc("BTYP"));
    for (const Record &r : lo.records())
        for (u32 t : {tag("DOOR"), tag("ACTI"), tag("FURN"), tag("MSTT"), tag("TREE"), tag("FLOR"), tag("TACT"), tag("APPA"), tag("IDLM")})
            if (r.type == t && !r.deleted() && lo.winner(r.form_id) == &r) btyp.add(r.form_id, r.type);

    // ---- aux tables ----
    Table<u32> edid_t(fourcc("EDID")), edhx(fourcc("EDHX")), fdir(fourcc("FDIR"));
    edhx.key_kind = OSK_REC_KEY_EDID_HASH;
    int edhx_collisions = 0;
    for (const auto &e : c.edids) {
        edid_t.add(e.first, c.edst.add(e.second));
        if (!e.second.empty() && !edhx.add(osk_rec_edid_hash(e.second.c_str()), e.first)) edhx_collisions++;
    }
    for (const auto &f : c.fdir) fdir.add(f.first, f.second);

    // ---- payloads ----
    auto push = [&](world::Payload p, const char *t, size_t n) {
        out.counts[t] = (int)n;
        out.payloads.push_back(std::move(p));
    };
    push(gmst.payload("records:GMST"), "GMST", gmst.rows.size());
    push(kywd.payload("records:KYWD"), "KYWD", kywd.rows.size());
    push(movt.payload("records:MOVT"), "MOVT", movt.rows.size());
    push(race.payload("records:RACE"), "RACE", race.rows.size());
    push(npc.payload("records:NPC_"), "NPC_", npc.rows.size());
    push(agro.payload("records:AGRO"), "AGRO", agro.rows.size());
    push(weap.payload("records:WEAP"), "WEAP", weap.rows.size());
    push(armo.payload("records:ARMO"), "ARMO", armo.rows.size());
    push(ammo.payload("records:AMMO"), "AMMO", ammo.rows.size());
    push(misc.payload("records:MISC"), "MISC", misc.rows.size());
    push(keym.payload("records:KEYM"), "KEYM", keym.rows.size());
    push(book.payload("records:BOOK"), "BOOK", book.rows.size());
    push(alch.payload("records:ALCH"), "ALCH", alch.rows.size());
    push(ingr.payload("records:INGR"), "INGR", ingr.rows.size());
    push(slgm.payload("records:SLGM"), "SLGM", slgm.rows.size());
    push(cont.payload("records:CONT"), "CONT", cont.rows.size());
    push(otft.payload("records:OTFT"), "OTFT", otft.rows.size());
    push(lvli.payload("records:LVLI"), "LVLI", lvli.rows.size());
    push(lvln.payload("records:LVLN"), "LVLN", lvln.rows.size());
    push(fact.payload("records:FACT"), "FACT", fact.rows.size());
    push(clas.payload("records:CLAS"), "CLAS", clas.rows.size());
    push(avif.payload("records:AVIF"), "AVIF", avif.rows.size());
    push(edid_t.payload("records:EDID"), "EDID", edid_t.rows.size());
    push(edhx.payload("records:EDHX"), "EDHX", edhx.rows.size());
    push(fdir.payload("records:FDIR"), "FDIR", fdir.rows.size());
    push(btyp.payload("records:BTYP"), "BTYP", btyp.rows.size());
    push(scrl.payload("records:SCRL"), "SCRL", scrl.rows.size());
    push(lvsp.payload("records:LVSP"), "LVSP", lvsp.rows.size());
    push(csty.payload("records:CSTY"), "CSTY", csty.rows.size());
    push(eczn.payload("records:ECZN"), "ECZN", eczn.rows.size());
    push(spgd.payload("records:SPGD"), "SPGD", spgd.rows.size());
    push(aspc.payload("records:ASPC"), "ASPC", aspc.rows.size());
    push(revb.payload("records:REVB"), "REVB", revb.rows.size());
    push(equp.payload("records:EQUP"), "EQUP", equp.rows.size());
    push(prke.payload("records:PRKE"), "PRKE", prke.rows.size());
    push(rela.payload("records:RELA"), "RELA", rela.rows.size());
    push(relx.payload("records:RELX"), "RELX", relx.rows.size());
    push(astp.payload("records:ASTP"), "ASTP", astp.rows.size());
    push(lcrt.payload("records:LCRT"), "LCRT", lcrt.rows.size());
    push(aact.payload("records:AACT"), "AACT", aact.rows.size());
    push(bptd.payload("records:BPTD"), "BPTD", bptd.rows.size());
    push(dual.payload("records:DUAL"), "DUAL", dual.rows.size());
    push(efsh.payload("records:EFSH"), "EFSH", efsh.rows.size());
    push(rfct.payload("records:RFCT"), "RFCT", rfct.rows.size());
    push(anio.payload("records:ANIO"), "ANIO", anio.rows.size());
    push(cams.payload("records:CAMS"), "CAMS", cams.rows.size());
    push(cpth.payload("records:CPTH"), "CPTH", cpth.rows.size());
    push(fstp.payload("records:FSTP"), "FSTP", fstp.rows.size());
    push(fsts.payload("records:FSTS"), "FSTS", fsts.rows.size());
    push(eyes.payload("records:EYES"), "EYES", eyes.rows.size());
    push(facx.payload("records:FACX"), "FACX", facx.rows.size());
    push(dise.payload("records:DISE"), "DISE", dise.rows.size());
    push(dobj.payload("records:DOBJ"), "DOBJ", dobj.rows.size());
    for (auto &qp : quest_payloads) out.payloads.push_back(std::move(qp));
    push(atkd.payload("records:ATKD"), "ATKD", atkd.rows.size());
    for (auto &sp : subrec_payloads) out.payloads.push_back(std::move(sp));
    auto pool = [&](u32 t, const char *name, const StrPool &p) {
        world::Payload pl;
        pl.key = table_key(t);
        pl.type = OSK_ASSET_RECORDS;
        pl.bytes = pool_bytes(t, p.data());
        pl.name = name;
        out.counts[name + 8] = (int)p.data().size();
        out.payloads.push_back(std::move(pl));
    };
    pool(fourcc("STRP"), "records:STRP", c.strp);
    pool(fourcc("EDST"), "records:EDST", c.edst);
    pool(fourcc("STRL"), "records:STRL", c.strl);
    // F3: actor placements + resolved appearance (tools/oskc/actor_records.cpp)
    actors::convert_actors(lo, st, opt.archive_files, out.actors, opt.pc_level);
    // F4: AI packages, schedules, door links, weapon attachments (tools/oskc/package_records.cpp)
    packages::convert_packages(lo, out.actors, out.actors.static_meshes_needed);
    {
        world::Payload pl;
        out.counts["NODE"] = nodes::convert(lo, opt.read_file, pl);
        out.payloads.push_back(std::move(pl));
    }
    props::convert_props(opt.archive_files, opt.read_file, anio_models, out.actors);
    for (auto &p : out.actors.payloads) { out.actors.payload_keys.insert(p.key); out.counts[p.name.substr(8)] = (int)p.bytes.size(); out.payloads.push_back(std::move(p)); }
    out.actors.payloads.clear();
    rep += out.actors.report;

    // ---- report ----
    appendf(rep, "\nrows per table (pools: bytes):\n");
    size_t total_bytes = 0;
    for (const auto &p : out.payloads) total_bytes += p.bytes.size();
    for (const auto &kv : out.counts) appendf(rep, "  %-5s %7d\n", kv.first.c_str(), kv.second);
    appendf(rep, "total payload bytes: %zu\n", total_bytes);
    appendf(rep, "GMST: types");
    for (const auto &kv : gmst_types) appendf(rep, " %c:%d", kv.first, kv.second);
    appendf(rep, ", unknown-type/short DATA: %d, name-hash collisions: %d; EDHX collisions: %d\n", gmst_bad, gmst_collisions,
            edhx_collisions);
    if (npc_face_checked)
        appendf(rep, "NPC FaceGen geometry present in archives for %d / %d NPCs (others: templated/creatures; paths left empty)\n",
                npc_face_found, npc_face_checked);
    appendf(rep, "\nlocalized string lookups (field: total, id 0 (empty), FAILED):\n");
    for (const auto &kv : c.strs) {
        appendf(rep, "  %-10s %6d %6d %6d\n", kv.first.c_str(), kv.second.total, kv.second.empty_id, kv.second.missing);
        out.string_failures += kv.second.missing;
        for (const auto &s : kv.second.samples) appendf(rep, "      e.g. %s\n", s.c_str());
    }
    appendf(rep, "string lookup failures: %d\n", out.string_failures);
    appendf(rep, "\nform references (field: total, null, UNRESOLVED | target types):\n");
    for (const auto &kv : c.refs) {
        appendf(rep, "  %-18s %6d %6d %6d |", kv.first.c_str(), kv.second.total, kv.second.null_refs, kv.second.missing);
        for (const auto &t : kv.second.target_types) appendf(rep, " %s:%d", t.first.c_str(), t.second);
        appendf(rep, "\n");
        out.unresolved_refs += kv.second.missing;
        for (const auto &s : kv.second.samples) appendf(rep, "      unresolved %s\n", s.c_str());
    }
    appendf(rep, "unresolved references: %d\n", out.unresolved_refs);
    if (!c.paths.empty()) {
        appendf(rep, "\nasset paths validated against the BSA listing (kind: total, MISSING):\n");
        for (const auto &kv : c.paths) {
            appendf(rep, "  %-10s %6d %6d\n", kv.first.c_str(), kv.second.total, kv.second.missing);
            for (const auto &s : kv.second.samples) appendf(rep, "      missing %s\n", s.c_str());
        }
    }
    (void)err;
    return true;
}

}  // namespace rec
}  // namespace osk
