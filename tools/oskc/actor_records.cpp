// Actor placements + resolved NPC appearance. See actor_records.h and shared/include/osk/actors.h.
#include "actor_records.h"
#include "alt_textures.h"

#include <osk/hash.h>
#include <osk/pak.h>
#include <osk/world.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <tuple>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace osk {
namespace actors {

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
std::string zstr(const Subrecord &s) { return std::string((const char *)s.data, strnlen((const char *)s.data, s.size)); }

// Same OSKR builder as records_convert (kept local: that one is file-private).
struct TableBuilder {
    u32 type;
    u16 key_kind = OSK_REC_KEY_FORM_ID;
    u32 row_size;
    std::vector<std::pair<u32, std::vector<u8>>> rows;
    std::vector<u32> lists;
    TableBuilder(u32 t, u32 rs) : type(t), row_size(rs) {}
    OskRecList list(const std::vector<u32> &flat, u32 width) {
        OskRecList l{};
        if (flat.empty()) return l;
        l.count = (u32)(flat.size() / width);
        while (lists.size() % width) lists.push_back(0);
        l.first = (u32)(lists.size() / width);
        lists.insert(lists.end(), flat.begin(), flat.end());
        return l;
    }
    template <typename Row> void add(u32 key, const Row &r) {
        std::vector<u8> b(sizeof(Row));
        std::memcpy(b.data(), &r, sizeof(Row));
        rows.emplace_back(key, std::move(b));
    }
    std::vector<u8> bytes() {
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
    world::Payload payload(u64 key, const std::string &name) {
        world::Payload p;
        p.key = key;
        p.type = OSK_ASSET_RECORDS;
        p.bytes = bytes();
        p.name = name;
        return p;
    }
};
u64 rtab_key(u32 fourcc) { return osk_synth_key(OSK_ASSET_RECORDS, OSK_REC_KIND_TABLE, fourcc, 0); }

struct Npc {
    u32 form = 0, race = 0, flags = 0, tplt = 0, outfit = 0, skin = 0;
    u32 hair_color = 0;            // HCLF (CLFM form)
    bool has_qnam = false;
    f32 qnam[3] = {1.f, 1.f, 1.f}; // QNAM texture lighting (skin colour), rgb 0..1
    u16 tflags = 0;
    f32 height = 1.f, weight = 50.f;
    std::vector<u32> head_parts, items;  // items: CNTO
    std::string name, edid;
};
struct Race {
    std::string skeleton[2];
    std::string edid;  // T-CHARS4: skeleton census in the report
    f32 height[2] = {1.f, 1.f};
    u32 skin = 0, armor_race = 0;
    std::vector<u32> head_parts[2];
};
struct Armo { u32 biped = 0; std::vector<u32> addons; };
struct Arma {
    u32 biped = 0, race = 0;
    std::vector<u32> races;
    std::string model[2];
    u8 priority[2] = {0, 0}, slider[2] = {0, 0};
};
struct Hdpt { std::string model; u8 type = 0, flags = 0; std::vector<u32> extra; };
struct Lvl {
    std::vector<u32> forms;
    std::vector<u32> entries; // 3 u32 each: level, form, count (as records.osk 'LVLN', osk/actors.h osk_lvln_choose)
    u8 flags = 0, chance_none = 0;
};

u32 mix(u32 h) {  // integer hash for deterministic levelled picks
    h ^= h >> 16; h *= 0x7feb352du; h ^= h >> 15; h *= 0x846ca68bu; h ^= h >> 16;
    return h;
}

struct Db {
    const esm::LoadOrder &lo;
    std::set<std::string> archive;
    std::unordered_map<u32, Npc> npc;
    std::unordered_map<u32, Race> race;
    std::unordered_map<u32, Armo> armo;
    std::unordered_map<u32, Arma> arma;
    std::unordered_map<u32, Hdpt> hdpt;
    std::unordered_map<u32, std::vector<u32>> otft;
    std::unordered_set<u32> weap;
    std::unordered_map<u32, Lvl> lvln, lvli;
    std::unordered_map<u32, u32> clfm;  // CLFM form -> CNAM rgba (u8 x4, little-endian r in the low byte)
    u32 level = 1;                      // what levelled lists are picked at now (osk_lvln_choose)
    explicit Db(const esm::LoadOrder &l) : lo(l) {}
    // The entry of a levelled list the game takes at `level` (osk/actors.h osk_lvln_choose), seed choosing among equals.
    u32 choose(const Lvl &l, u32 seed) const {
        const int i = osk_lvln_choose(l.entries.data(), (u32)(l.entries.size() / 3), l.flags, level, seed);
        return i < 0 ? 0 : l.entries[(size_t)i * 3 + 1];
    }

    u32 ref(const Record &r, u32 local) const { return local ? lo.resolve(r.plugin, local) : 0; }
    bool has(const std::string &p) const { return archive.empty() || archive.count(p) != 0 || archive.count(oskv::model_of(p)) != 0; }

    // Levelled pick: flatten nested lists, choose by seed.
    u32 pick(const std::unordered_map<u32, Lvl> &m, u32 form, u32 seed, int depth = 0) const {
        for (; depth < 8; depth++) {
            auto it = m.find(form);
            if (it == m.end()) return form;
            if (it->second.forms.empty()) return 0;
            form = choose(it->second, mix(seed + (u32)depth * 977u));
        }
        return 0;
    }
    // LVLI expansion for outfits: "use all" (LVLF 0x4) lists give every entry, others one pick.
    void expand_items(u32 form, u32 seed, std::vector<u32> &out, int depth = 0) const {
        auto it = lvli.find(form);
        if (it == lvli.end()) { out.push_back(form); return; }
        if (depth >= 8 || it->second.forms.empty()) return;
        if (it->second.flags & OSK_LVLF_USE_ALL) { // every entry the level reaches
            for (size_t i = 0; i + 2 < it->second.entries.size(); i += 3)
                if (it->second.entries[i] <= level) expand_items(it->second.entries[i + 1], seed, out, depth + 1);
        } else {
            expand_items(choose(it->second, mix(seed + (u32)depth * 977u)), seed, out, depth + 1);
        }
    }
    const Npc *npc_of(u32 form, u32 seed) const {
        u32 f = pick(lvln, form, seed);
        auto it = npc.find(f);
        return it == npc.end() ? nullptr : &it->second;
    }
    // Follow TPLT while the template flag is set.
    const Npc *follow(const Npc *n, u16 flag, u32 seed, bool *templated) const {
        for (int i = 0; i < 8 && n && (n->tflags & flag) && n->tplt; i++) {
            const Npc *t = npc_of(n->tplt, seed);
            if (!t) break;
            *templated = true;
            n = t;
        }
        return n;
    }
    bool arma_matches(const Arma &a, u32 r) const {
        if (a.race == r) return true;
        return std::find(a.races.begin(), a.races.end(), r) != a.races.end();
    }
    // Addons of an ARMO usable by race r (falls back to the race's armour race).
    std::vector<u32> addons_for(u32 armo_form, u32 r) const {
        std::vector<u32> out;
        auto it = armo.find(armo_form);
        if (it == armo.end()) return out;
        for (int pass = 0; pass < 2 && out.empty(); pass++) {
            u32 rr = r;
            if (pass == 1) {
                auto ri = race.find(r);
                if (ri == race.end() || !ri->second.armor_race) break;
                rr = ri->second.armor_race;
            }
            for (u32 ad : it->second.addons) {
                auto ai = arma.find(ad);
                if (ai != arma.end() && arma_matches(ai->second, rr)) out.push_back(ad);
            }
        }
        return out;
    }
    // Model path for sex + weight, choosing the _0/_1 variant that exists.
    std::string arma_model(const Arma &a, int sex, f32 weight) const {
        std::string m = a.model[sex].empty() ? a.model[sex ^ 1] : a.model[sex];
        if (m.size() > 6 && (m.compare(m.size() - 6, 6, "_0.nif") == 0 || m.compare(m.size() - 6, 6, "_1.nif") == 0)) {
            std::string v = m;
            v[v.size() - 5] = weight < 50.f ? '0' : '1';
            if (has(v)) return v;
        }
        return m;
    }
};

std::string id8(u32 form) { char b[12]; std::snprintf(b, sizeof b, "%08X", form); return b; }
std::string norm_model(const std::string &raw) { return raw.empty() ? raw : esm::normalize_asset_path(raw, "meshes/"); }

}  // namespace

bool convert_actors(const esm::LoadOrder &lo, const esm::StringTables *st, const std::vector<std::string> &archive_files,
                    Result &out, u32 pc_level) {
    (void)st;
    out = Result();
    Db db(lo);
    if (!pc_level) pc_level = 1;
    db.level = pc_level;
    // what the level of a levelled placement depends on: encounter zones (ECZN) of refs, cells and worlds, and the
    // modifiers' multipliers (GMST fLeveledActorMult*)
    struct Zone { s8 min = 0, max = 0; u8 flags = 0; };
    std::unordered_map<u32, Zone> zones;
    std::unordered_map<u32, u32> cell_zone, world_zone;        // CELL / WRLD -> ECZN
    std::map<std::tuple<u32, s32, s32>, u32> grid_cell;          // exterior (world, x, y) -> CELL
    f32 mult[4] = {1.f, 1.f, 1.f, 1.f};                          // easy, medium, hard, very hard
    std::unordered_map<u32, u32> achr_zone;
    std::unordered_map<u32, u8> achr_mod;
    db.archive.insert(archive_files.begin(), archive_files.end());
    Stats &S = out.stats;
    std::string &rep = out.report;

    std::vector<const Record *> achrs;
    RecordData d;
    for (const Record &r : lo.records()) {
        if (lo.winner(r.form_id) != &r) continue;
        if (r.type == tag("ACHR")) {
            if (r.deleted()) S.achr_deleted++;
            else achrs.push_back(&r);
            continue;
        }
        if (r.deleted()) continue;
        u32 t = r.type;
        if (t == tag("ECZN") || t == tag("CELL") || t == tag("WRLD") || t == tag("GMST")) {
            if (!lo.read(r, d)) continue;
            if (t == tag("ECZN")) {
                Zone z;
                if (const Subrecord *s = d.find(tag("DATA")); s && s->size >= 12) z.min = (s8)s->data[9], z.flags = s->data[10], z.max = (s8)s->data[11];
                zones[r.form_id] = z;
            } else if (t == tag("GMST")) {
                static const char *names[4] = {"fLeveledActorMultEasy", "fLeveledActorMultMedium", "fLeveledActorMultHard", "fLeveledActorMultVeryHard"};
                const std::string e = d.zstring(tag("EDID"));
                for (int k = 0; k < 4; k++)
                    if (e == names[k]) d.get(tag("DATA"), mult[k]);
            } else {
                if (const Subrecord *s = d.find(tag("XEZN")); s && s->size >= 4) (t == tag("CELL") ? cell_zone : world_zone)[r.form_id] = db.ref(r, rd32(s->data));
                if (t == tag("CELL") && r.parent_world)
                    if (const Subrecord *s = d.find(tag("XCLC")); s && s->size >= 8) grid_cell[{r.parent_world, (s32)rd32(s->data), (s32)rd32(s->data + 4)}] = r.form_id;
            }
            continue;
        }
        if (t != tag("NPC_") && t != tag("RACE") && t != tag("ARMO") && t != tag("ARMA") && t != tag("HDPT") &&
            t != tag("WEAP") && t != tag("OTFT") && t != tag("LVLN") && t != tag("LVLI") && t != tag("CLFM"))
            continue;
        if (t == tag("WEAP")) { db.weap.insert(r.form_id); continue; }
        if (!lo.read(r, d)) continue;
        if (t == tag("NPC_")) {
            Npc n;
            n.form = r.form_id;
            n.edid = d.zstring(tag("EDID"));
            n.name = lo.lstring(r, d, tag("FULL"));
            if (const Subrecord *s = d.find(tag("RNAM")); s && s->size >= 4) n.race = db.ref(r, rd32(s->data));
            if (const Subrecord *s = d.find(tag("TPLT")); s && s->size >= 4) n.tplt = db.ref(r, rd32(s->data));
            if (const Subrecord *s = d.find(tag("DOFT")); s && s->size >= 4) n.outfit = db.ref(r, rd32(s->data));
            if (const Subrecord *s = d.find(tag("WNAM")); s && s->size >= 4) n.skin = db.ref(r, rd32(s->data));
            if (const Subrecord *s = d.find(tag("ACBS")); s && s->size >= 20) {
                n.flags = rd32(s->data);
                n.tflags = rd16(s->data + 18);
            }
            if (const Subrecord *s = d.find(tag("HCLF")); s && s->size >= 4) n.hair_color = db.ref(r, rd32(s->data));
            if (const Subrecord *s = d.find(tag("QNAM")); s && s->size >= 12) {
                for (int k = 0; k < 3; k++) n.qnam[k] = rdf(s->data + 4 * k);
                n.has_qnam = true;
            }
            d.get(tag("NAM6"), n.height);
            d.get(tag("NAM7"), n.weight);
            for (const auto &s : d.subs())
                if (s.type == tag("PNAM") && s.size >= 4) n.head_parts.push_back(db.ref(r, rd32(s.data)));
                else if (s.type == tag("CNTO") && s.size >= 4) n.items.push_back(db.ref(r, rd32(s.data)));
            db.npc[r.form_id] = std::move(n);
        } else if (t == tag("RACE")) {
            Race x;
            x.edid = d.zstring(tag("EDID"));
            if (const Subrecord *s = d.find(tag("DATA")); s && s->size >= 24) {
                x.height[0] = rdf(s->data + 16);
                x.height[1] = rdf(s->data + 20);
            }
            if (const Subrecord *s = d.find(tag("WNAM")); s && s->size >= 4) x.skin = db.ref(r, rd32(s->data));
            if (const Subrecord *s = d.find(tag("RNAM")); s && s->size >= 4) x.armor_race = db.ref(r, rd32(s->data));
            // Skeletons (first ANAM after MNAM/FNAM, before NAM0) and default head parts (HEAD in the head-data
            // section after NAM0, whose MNAM/FNAM markers select the sex).
            int state = -1;
            bool head = false, got[2] = {false, false};
            for (const auto &s : d.subs()) {
                if (s.type == tag("NAM0")) { head = true; state = -1; }
                else if (s.type == tag("MNAM")) state = 0;
                else if (s.type == tag("FNAM")) state = 1;
                else if (!head && s.type == tag("ANAM") && state >= 0 && !got[state]) {
                    x.skeleton[state] = norm_model(zstr(s));
                    got[state] = true;
                } else if (head && s.type == tag("HEAD") && state >= 0 && s.size >= 4) {
                    x.head_parts[state].push_back(db.ref(r, rd32(s.data)));
                }
            }
            db.race[r.form_id] = std::move(x);
        } else if (t == tag("ARMO")) {
            Armo a;
            if (const Subrecord *s = d.find(tag("BODT")); s && s->size >= 4) a.biped = rd32(s->data);
            else if (const Subrecord *s2 = d.find(tag("BOD2")); s2 && s2->size >= 4) a.biped = rd32(s2->data);
            for (const auto &s : d.subs())
                if (s.type == tag("MODL") && s.size >= 4) a.addons.push_back(db.ref(r, rd32(s.data)));
            db.armo[r.form_id] = std::move(a);
        } else if (t == tag("ARMA")) {
            Arma a;
            if (const Subrecord *s = d.find(tag("BODT")); s && s->size >= 4) a.biped = rd32(s->data);
            else if (const Subrecord *s2 = d.find(tag("BOD2")); s2 && s2->size >= 4) a.biped = rd32(s2->data);
            if (const Subrecord *s = d.find(tag("RNAM")); s && s->size >= 4) a.race = db.ref(r, rd32(s->data));
            if (const Subrecord *s = d.find(tag("DNAM")); s && s->size >= 4) {
                a.priority[0] = s->data[0];
                a.priority[1] = s->data[1];
                a.slider[0] = s->data[2];
                a.slider[1] = s->data[3];
            }
            for (int sx = 0; sx < 2; sx++) { // (its textures: horses' coats, the holds' Stormcloaks, clothes in other colours)
                a.model[sx] = norm_model(d.zstring(sx ? tag("MOD3") : tag("MOD2")));
                const auto alts = oskv::alt_textures(lo, r, d.find(sx ? tag("MO3S") : tag("MO2S")));
                const std::string v = oskv::worn_variant(a.model[sx], alts);
                if (v.empty()) continue;
                for (const char *w : {"_0.nif", "_1.nif"}) { // both weights
                    std::string vp = v;
                    const bool pair = vp.size() > 6 && vp[vp.size() - 6] == '_';
                    if (pair) vp.replace(vp.size() - 6, 6, w);
                    std::string &rows = out.variants[vp];
                    if (rows.empty()) for (const auto &x : alts) rows += id8(r.form_id) + "\t" + vp + "\t" + oskv::model_of(vp) + "\t" + x.row() + "\n";
                    if (!pair) break;
                }
                a.model[sx] = v;
            }
            for (const auto &s : d.subs())
                if (s.type == tag("MODL") && s.size >= 4) a.races.push_back(db.ref(r, rd32(s.data)));
            db.arma[r.form_id] = std::move(a);
        } else if (t == tag("HDPT")) {
            Hdpt h;
            h.model = norm_model(d.zstring(tag("MODL")));
            if (const Subrecord *s = d.find(tag("DATA")); s && s->size >= 1) h.flags = s->data[0];
            if (const Subrecord *s = d.find(tag("PNAM")); s && s->size >= 1) h.type = s->data[0];
            for (const auto &s : d.subs())
                if (s.type == tag("HNAM") && s.size >= 4) h.extra.push_back(db.ref(r, rd32(s.data)));
            db.hdpt[r.form_id] = std::move(h);
        } else if (t == tag("CLFM")) {
            if (const Subrecord *s = d.find(tag("CNAM")); s && s->size >= 4) db.clfm[r.form_id] = rd32(s->data);
        } else if (t == tag("OTFT")) {
            std::vector<u32> v;
            if (const Subrecord *s = d.find(tag("INAM")))
                for (u32 i = 0; i + 4 <= s->size; i += 4) v.push_back(db.ref(r, rd32(s->data + i)));
            db.otft[r.form_id] = std::move(v);
        } else {
            Lvl l;
            if (const Subrecord *s = d.find(tag("LVLF")); s && s->size >= 1) l.flags = s->data[0];
            if (const Subrecord *s = d.find(tag("LVLD")); s && s->size >= 1) l.chance_none = s->data[0];
            for (const auto &s : d.subs())
                if (s.type == tag("LVLO") && s.size >= 8) {
                    l.forms.push_back(db.ref(r, rd32(s.data + 4)));
                    l.entries.insert(l.entries.end(), {(u32)rd16(s.data), l.forms.back(), (u32)(s.size >= 10 ? rd16(s.data + 8) : 1)});
                }
            (t == tag("LVLN") ? db.lvln : db.lvli)[r.form_id] = std::move(l);
        }
    }

    // ---- ARMA / HDPT tables ----
    TableBuilder arma_t(OSK_FOURCC('A', 'R', 'M', 'A'), sizeof(OskRecArma));
    TableBuilder hdpt_t(OSK_FOURCC('H', 'D', 'P', 'T'), sizeof(OskRecHdpt));
    // Strings: ARMA/HDPT model paths and NPC names live in a private pool 'ASTR' (same layout as 'STRP').
    std::vector<char> pool(1, 0);
    std::unordered_map<std::string, u32> pool_idx;
    auto str = [&](const std::string &s) -> u32 {
        if (s.empty()) return 0;
        auto it = pool_idx.find(s);
        if (it != pool_idx.end()) return it->second;
        u32 o = (u32)pool.size();
        pool.insert(pool.end(), s.begin(), s.end());
        pool.push_back(0);
        pool_idx[s] = o;
        return o;
    };
    for (const auto &kv : db.arma) {
        OskRecArma a{};
        for (int s = 0; s < 2; s++) {
            a.model[s] = str(kv.second.model[s]);
            a.model_key[s] = kv.second.model[s].empty() ? 0 : osk_path_key(kv.second.model[s].c_str());
            a.priority[s] = kv.second.priority[s];
            a.weight_slider[s] = kv.second.slider[s];
        }
        a.biped_flags = kv.second.biped;
        a.race = kv.second.race;
        a.races = arma_t.list(kv.second.races, 1);
        arma_t.add(kv.first, a);
    }
    for (const auto &kv : db.hdpt) {
        OskRecHdpt h{};
        h.model = str(kv.second.model);
        h.model_key = kv.second.model.empty() ? 0 : osk_path_key(kv.second.model.c_str());
        h.type = kv.second.type;
        h.flags = kv.second.flags;
        h.extra = hdpt_t.list(kv.second.extra, 1);
        hdpt_t.add(kv.first, h);
    }
    S.arma = (int)db.arma.size();
    S.hdpt = (int)db.hdpt.size();

    // ---- NPC looks (per resolved NPC placed by an ACHR) ----
    TableBuilder look_t(OSK_FOURCC('N', 'P', 'C', 'A'), sizeof(OskRecNpcLook));
    std::unordered_set<u32> look_done;
    struct CensusRow { u32 placements = 0, tamriel = 0, interior = 0; std::map<std::string, u32> races; };
    std::map<std::string, CensusRow> census;  // T-CHARS4: skeleton path -> placements
    u32 creature_picks = 0;                   // T-CHARS4: levelled creature placements resolved per placement
    std::set<std::string> meshes_needed;
    std::unordered_map<u32, std::vector<std::string>> look_paths;
    const char *dbg_env = std::getenv("OSK_ACTOR_DEBUG");
    u32 dbg = dbg_env ? (u32)std::strtoul(dbg_env, nullptr, 16) : 0;
    // 'BODY': who somebody is under what they wear (the race's skin whole, the head): the game dresses the people it picks
    // from levelled lists itself, at their level (osk/actors.h).
    TableBuilder body_t(OSK_FOURCC('B', 'O', 'D', 'Y'), sizeof(OskRecNpcLook));
    auto build_look = [&](const Npc &base, u32 seed, bool body = false) {
        if (!body && !look_done.insert(base.form).second) return;
        bool templated = false;
        const Npc *traits = db.follow(&base, 0x0001, seed, &templated);
        const Npc *inv = db.follow(&base, 0x0100, seed, &templated);
        OskRecNpcLook L{};
        L.traits_npc = traits->form;
        L.inventory_npc = inv->form;
        bool any = false;
        if (!body) out.look_parts[base.form] = {inv->form, db.follow(&base, 0x0010, seed, &any)->form, db.follow(&base, 0x0002, seed, &any)->form};
        L.race = traits->race;
        int sex = (traits->flags & 1) ? 1 : 0;
        L.flags = (sex ? OSK_LOOK_F_FEMALE : 0) | (templated ? OSK_LOOK_F_TEMPLATED : 0);
        L.weight = traits->weight;
        L.name = str(base.name.empty() ? traits->name : base.name);
        auto ri = db.race.find(L.race);
        const Race *rc = ri == db.race.end() ? nullptr : &ri->second;
        L.height = traits->height * (rc ? rc->height[sex] : 1.f);
        // [T-CHARS] actor colours: QNAM skin colour (tints the SKIN-class body/hands/feet shapes), HCLF hair colour
        if (traits->has_qnam) {
            for (int k = 0; k < 3; k++) {
                f32 v = traits->qnam[k] * 255.f + 0.5f;
                L.skin_color[k] = (u8)(v < 0.f ? 0.f : v > 255.f ? 255.f : v);
            }
            L.skin_color[3] = 1;
            S.looks_skin_color++;
        }
        if (auto ci = db.clfm.find(traits->hair_color); traits->hair_color && ci != db.clfm.end()) {
            for (int k = 0; k < 3; k++) L.hair_color[k] = (u8)(ci->second >> (8 * k));
            L.hair_color[3] = 1;
            S.looks_hair_color++;
        }
        if (dbg == base.form)
            std::fprintf(stderr, "npc %08X traits %08X qnam %d %.3f %.3f %.3f hclf %08X -> %02x%02x%02x\n", base.form,
                         traits->form, traits->has_qnam, traits->qnam[0], traits->qnam[1], traits->qnam[2],
                         traits->hair_color, L.hair_color[0], L.hair_color[1], L.hair_color[2]);
        if (rc) {
            std::string sk = rc->skeleton[sex].empty() ? rc->skeleton[0] : rc->skeleton[sex];
            if (!sk.empty()) {
                L.skeleton_key = osk_path_key(sk.c_str());
                std::string hkx = sk;
                if (hkx.size() > 4 && hkx.compare(hkx.size() - 4, 4, ".nif") == 0) {
                    hkx.replace(hkx.size() - 4, 4, ".hkx");
                    L.skeleton_hkx_key = osk_path_key(hkx.c_str());
                }
            }
        }
        if (!L.skeleton_key) S.looks_no_skeleton++;
        std::vector<u32> flat;
        std::vector<std::string> paths;
        auto add_mesh = [&](const std::string &p, u32 slots, u32 src) {
            if (p.empty()) return;
            u64 k = osk_path_key(p.c_str());
            flat.push_back((u32)k);
            flat.push_back((u32)(k >> 32));
            flat.push_back(slots);
            flat.push_back(src);
            paths.push_back(p);
            meshes_needed.insert(p);
            S.mesh_refs++;
            if (!db.has(p)) S.mesh_paths_missing++;
        };
        // outfit
        std::vector<std::pair<u32, u32>> outfit_addons;  // (arma, priority)
        u32 covered = 0;
        L.outfit = body ? 0 : inv->outfit;
        if (auto oi = db.otft.find(L.outfit); oi != db.otft.end()) {
            std::vector<u32> items;
            for (u32 item : oi->second) db.expand_items(item, seed, items);
            // T-INTROVIS: equip conflicts use the ARMO's own biped slots (as the game does); the ARMA slots only say
            // which body parts the mesh hides. Testing ARMA slots dropped e.g. the Imperial light cuirass (ARMA body |
            // forearms | calves) after the boots (ARMA feet | calves): soldiers walked about in the skin body.
            u32 equipped = 0;
            for (u32 a : items) {
                auto ai = db.armo.find(a);
                const u32 slots = ai != db.armo.end() ? ai->second.biped : 0;
                if (dbg == base.form) std::fprintf(stderr, "npc %08X outfit %08X item %08X slots %08X addons %zu\n", base.form, inv->outfit, a, slots, db.addons_for(a, L.race).size());
                if (slots & equipped) continue;  // slot already taken by an earlier item
                equipped |= slots;
                for (u32 ad : db.addons_for(a, L.race)) {
                    const Arma &am = db.arma.at(ad);
                    if (dbg == base.form) std::fprintf(stderr, "   arma %08X biped %08X model '%s' covered %08X\n", ad, am.biped, db.arma_model(am, sex, L.weight).c_str(), covered);
                    covered |= am.biped;
                    outfit_addons.emplace_back(ad, am.priority[sex]);
                }
            }
        }
        L.covered = covered;
        if (!body) out.look_slots[base.form] = covered;
        // race (or NPC) skin parts not covered by the outfit
        u32 skin = traits->skin ? traits->skin : (rc ? rc->skin : 0);
        for (u32 ad : db.addons_for(skin, L.race)) {
            const Arma &am = db.arma.at(ad);
            // main slot (head/body/hands/feet) filled by the outfit. T-CHARS4: a whole-body skin addon (body bit set:
            // draugr 0xD = head|body|hands) only gives way to body armour, not to a helmet
            if ((am.biped & 0x4u) ? (covered & 0x4u) != 0 : (am.biped & covered & 0x8Du) != 0) continue;
            // the skin's head addon: the head comes from FaceGen / head parts below. T-CHARS4: only for races with
            // heads of their own (humanoids); a creature's whole body is one skin ARMA with the head bit set (bear 0x1,
            // falmer 0x5, draugr / giant 0xD): skipping it left bears, giants, mammoths, falmer... without a body.
            bool own_head = rc && (!rc->head_parts[sex].empty() || !traits->head_parts.empty());
            if ((am.biped & 0x1u) && own_head && !(am.biped & 0x4u)) continue;
            add_mesh(db.arma_model(am, sex, L.weight), am.biped, ad);
        }
        std::stable_sort(outfit_addons.begin(), outfit_addons.end(), [](auto &a, auto &b) { return a.second > b.second; });
        for (auto &oa : outfit_addons) {
            const Arma &am = db.arma.at(oa.first);
            add_mesh(db.arma_model(am, sex, L.weight), am.biped, oa.first);
        }
        const u32 head_at = (u32)(flat.size() / 4) + 1;
        // head: FaceGen geometry of the traits NPC, else head parts (NPC's, then race defaults by type)
        u32 owner = traits->form >> 24;
        std::string face;
        if (owner < lo.plugins().size()) {
            std::string pl = lo.plugins()[owner]->name;
            for (auto &ch : pl) ch = (char)std::tolower((unsigned char)ch);
            char g[160];
            std::snprintf(g, sizeof g, "meshes/actors/character/facegendata/facegeom/%s/%08x.nif", pl.c_str(),
                          traits->form & 0xFFFFFFu);
            if (!db.archive.empty() && db.archive.count(g)) face = g;
        }
        if (!face.empty()) {
            L.flags |= OSK_LOOK_F_FACEGEN;
            add_mesh(face, 0x1u | 0x2u, traits->form);
            S.looks_facegen++;
        } else {
            std::vector<u32> parts = traits->head_parts;
            u32 have_types = 0;
            for (u32 p : parts)
                if (auto hi = db.hdpt.find(p); hi != db.hdpt.end()) have_types |= 1u << hi->second.type;
            if (rc)
                for (u32 p : rc->head_parts[sex])
                    if (auto hi = db.hdpt.find(p); hi != db.hdpt.end() && !(have_types & (1u << hi->second.type)))
                        parts.push_back(p);
            std::unordered_set<u32> seen;
            for (size_t i = 0; i < parts.size() && i < 64; i++) {
                auto hi = db.hdpt.find(parts[i]);
                if (hi == db.hdpt.end() || !seen.insert(parts[i]).second) continue;
                for (u32 e : hi->second.extra) parts.push_back(e);
                add_mesh(hi->second.model, 0x1u, parts[i]);
            }
            if (!parts.empty()) { L.flags |= OSK_LOOK_F_HEAD_PARTS; S.looks_head_parts++; }
        }
        if (flat.size() / 4 >= head_at && head_at < 256) L.flags |= head_at << OSK_LOOK_HEAD_SHIFT;
        if (flat.empty()) S.looks_no_meshes++;
        L.meshes = (body ? body_t : look_t).list(flat, 4);
        if (body) { L.pad0 = rc ? rc->armor_race : 0; body_t.add(base.form, L); S.bodies++; return; }
        look_t.add(base.form, L);
        look_paths[base.form] = paths;
        S.looks++;
    };

    // ---- ACHR ----
    TableBuilder achr_t(OSK_FOURCC('A', 'C', 'H', 'R'), sizeof(OskRecActorRef));
    TableBuilder alvl_t(OSK_FOURCC('A', 'L', 'V', 'L'), sizeof(OskRecActorLevel));
    // encounter zones: of a cell (exterior ones by their place: a persistent ref's parent is the world's own cell)
    std::unordered_map<u32, u32> zone_of;                      // CELL / WRLD -> ECZN
    std::map<std::pair<u32, u32>, u32> zone_at;                // world, grid key -> ECZN
    for (const Record &r : lo.records()) {
        if ((r.type != tag("CELL") && r.type != tag("WRLD")) || lo.winner(r.form_id) != &r || !lo.read(r, d)) continue;
        const Subrecord *z = d.find(tag("XEZN")), *g = d.find(tag("XCLC"));
        if (!z || z->size < 4) continue;
        const u32 f = zone_of[r.form_id] = db.ref(r, rd32(z->data));
        if (r.type == tag("CELL") && g && g->size >= 8 && r.parent_world)
            zone_at[{r.parent_world, osk_rec_grid_key((s32)rd32(g->data), (s32)rd32(g->data + 4))}] = f;
    }
    // what decides the level of a placement: its zone (its own, else its cell's, else its world's) and its modifier
    auto level_of = [&](const Record &r, RecordData &rd, s16 gx, s16 gy) {
        OskRecActorLevel v{};
        if (const Subrecord *s = rd.find(tag("XLCM")); s && s->size >= 4 && rd32(s->data) < 4) v.mod = (u8)(rd32(s->data) + 1);
        if (const Subrecord *s = rd.find(tag("XEZN")); s && s->size >= 4) v.zone = db.ref(r, rd32(s->data));
        auto in = [&](u32 f) { auto it = zone_of.find(f); return it == zone_of.end() ? 0u : it->second; };
        if (!v.zone && r.parent_world)
            if (auto it = zone_at.find({r.parent_world, osk_rec_grid_key(gx, gy)}); it != zone_at.end()) v.zone = it->second;
        if (!v.zone) v.zone = in(r.parent_cell);
        if (!v.zone) v.zone = in(r.parent_world);
        RecordData zd;
        if (const Record *z = v.zone ? lo.winner(v.zone) : nullptr; z && z->type == tag("ECZN") && lo.read(*z, zd)) {
            if (const Subrecord *s = zd.find(tag("DATA")); s && s->size >= 12)
                v.min_level = s->data[9], v.zone_flags = s->data[10], v.max_level = s->data[11];
        } else v.zone = 0;
        return v;
    };
    // ---- XLIB: things in the place of one from a levelled list ----
    TableBuilder standin_t(OSK_FOURCC('X', 'L', 'I', 'B'), sizeof(OskRecStandIn));
    u32 standins = 0, staying = 0;
    std::set<u32> kept; // what can be taken, opened or picked: only for these does it matter that they never come back
    for (const Record &r : lo.records())
        for (const char *t : {"WEAP", "ARMO", "AMMO", "ALCH", "BOOK", "MISC", "INGR", "SLGM", "KEYM", "SCRL", "DOOR", "CONT", "FLOR", "TREE"})
            if (!std::memcmp(&r.type, t, 4)) kept.insert(r.form_id);
    for (const Record &r : lo.records()) {
        if (r.type != tag("REFR") || (r.flags & esm::REC_DELETED) || lo.winner(r.form_id) != &r || !lo.read(r, d)) continue;
        const Subrecord *s = d.find(tag("XLIB")), *at = d.find(tag("DATA")), *n = d.find(tag("XCNT"));
        if (!at || at->size < 24) continue;
        OskRecStandIn row{};
        if (s && s->size >= 4) row.list = db.ref(r, rd32(s->data));
        if (n && n->size >= 4) row.count = (u16)std::clamp((s32)rd32(n->data), 0, 0xFFFF);
        row.flags = (u16)((r.flags >> 29) & 3u);
        const Subrecord *b = d.find(tag("NAME"));
        const bool stays = row.flags & OSK_STANDIN_F_NO_RESPAWN && b && b->size >= 4 && kept.count(db.ref(r, rd32(b->data)));
        if (!row.list && row.count < 2 && !stays) continue;
        staying += stays;
        standin_t.add(r.form_id, row);
        if (!row.list) continue;
        standins++;
        const OskRecActorLevel v = level_of(r, d, (s16)std::floor(rdf(at->data) / OSK_CELL_SIZE), (s16)std::floor(rdf(at->data + 4) / OSK_CELL_SIZE));
        if (v.zone || v.mod) alvl_t.add(r.form_id, v);
    }
    std::set<u32> placed_bases;
    std::map<u32, std::map<u32, std::vector<u32>>> cells;  // world -> (grid key | cell id) -> refs
    out.placements_csv = "ref,base,npc,world,cell,gx,gy,x,y,z,flags,edid,race,meshes\n";
    for (const Record *r : achrs) {
        if (!lo.read(*r, d)) continue;
        OskRecActorRef a{};
        if (const Subrecord *s = d.find(tag("NAME")); s && s->size >= 4) a.base = db.ref(*r, rd32(s->data));
        if (const Subrecord *s = d.find(tag("DATA")); s && s->size >= 24)
            for (int i = 0; i < 3; i++) { a.pos[i] = rdf(s->data + i * 4); a.rot[i] = rdf(s->data + 12 + i * 4); }
        a.scale = 1.f;
        d.get(tag("XSCL"), a.scale);
        if (const Subrecord *s = d.find(tag("XESP")); s && s->size >= 8) {
            a.enable_parent = db.ref(*r, rd32(s->data));
            if (rd32(s->data + 4) & 1) a.flags |= OSK_ACTOR_F_PARENT_OPPOSITE;
        }
        if (r->flags & esm::REC_INITIALLY_DISABLED) { a.flags |= OSK_ACTOR_F_INITIALLY_DISABLED; S.achr_disabled++; }
        if (r->flags & esm::REC_PERSISTENT) a.flags |= OSK_ACTOR_F_PERSISTENT;
        if (r->flags & esm::REC_STARTS_DEAD) a.flags |= OSK_ACTOR_F_STARTS_DEAD;
        {   // default enable state (no quests run yet): Skyrim ignores own InitiallyDisabled when XESP is present
            // and evaluates recursively up the XESP parent chain (root_enabled XOR sum of opposite bits).
            bool en = !(r->flags & esm::REC_INITIALLY_DISABLED);
            if (a.enable_parent) {
                bool flip = (a.flags & OSK_ACTOR_F_PARENT_OPPOSITE) != 0;
                u32 parent = a.enable_parent;
                for (int depth = 0; parent && depth < 16; depth++) {
                    const Record *p = lo.winner(parent);
                    if (!p) { en = !flip; break; }
                    u32 next = 0;
                    bool next_opp = false;
                    RecordData pd;
                    if (lo.read(*p, pd))
                        if (const Subrecord *s = pd.find(tag("XESP")); s && s->size >= 8) {
                            next = lo.resolve(p->plugin, rd32(s->data));
                            next_opp = (rd32(s->data + 4) & 1) != 0;
                        }
                    if (!next) {
                        bool root_en = !(p->flags & esm::REC_INITIALLY_DISABLED);
                        en = flip ? !root_en : root_en;
                        break;
                    }
                    if (next_opp) flip = !flip;
                    parent = next;
                }
            }
            if (en) { a.flags |= OSK_ACTOR_F_DEFAULT_ENABLED; S.achr_enabled++; }
        }
        a.cell = r->parent_cell;
        a.world = r->parent_world;
        a.grid_x = (s16)std::floor(a.pos[0] / OSK_CELL_SIZE);
        a.grid_y = (s16)std::floor(a.pos[1] / OSK_CELL_SIZE);
        if (db.lvln.count(a.base)) { a.flags |= OSK_ACTOR_F_LEVELLED; S.achr_levelled++; }
        {
            const OskRecActorLevel v = level_of(*r, d, a.grid_x, a.grid_y);
            if (v.zone || v.mod) { alvl_t.add(r->form_id, v); S.achr_level++; S.achr_zone += v.zone != 0; }
            s32 lv = (s32)(pc_level ? pc_level : 1u);
            if (v.zone) {
                if (v.min_level && lv < (s32)v.min_level && !(v.zone_flags & 2)) lv = (s32)v.min_level;
                if (v.max_level && lv > (s32)v.max_level) lv = (s32)v.max_level;
            }
            const f32 m = (v.mod >= 1 && v.mod <= 4) ? mult[v.mod - 1] : 1.f;
            lv = (s32)std::floor((f32)lv * m + 0.5f);
            db.level = (u32)(lv < 1 ? 1 : lv);
        }
        const Npc *n = db.npc_of(a.base, r->form_id);
        if (n) { // T-CHARS4: a levelled creature (LvlAnimalForestPredator -> wolf | bear | sabre cat...) is the creature its
            // traits template picks for this placement; the look used to be built once per base NPC with the first
            // placement's pick, so every forest predator in the game was the same species
            bool tpl = false;
            const Npc *tr = db.follow(n, 0x0001, r->form_id, &tpl);
            auto ri = tr ? db.race.find(tr->race) : db.race.end();
            if (tpl && tr != n && ri != db.race.end() && !ri->second.skeleton[0].empty() &&
                ri->second.skeleton[0].compare(0, 24, "meshes/actors/character/") != 0) {
                n = tr;
                creature_picks++;
            }
        }
        if (n) {
            a.npc = n->form;
            build_look(*n, r->form_id);
            a.flags |= OSK_ACTOR_F_HAS_LOOK;
        } else {
            S.achr_unresolved++;
        }
        achr_t.add(r->form_id, a);
        placed_bases.insert(a.base);
        S.achr++;
        std::string race_edid;
        { // T-CHARS4: placements per skeleton (and race) for the report
            std::string sk = "(no look)", rname = "?";
            if (n) {
                bool templated = false;
                const Npc *tr = db.follow(n, 0x0001, r->form_id, &templated);
                auto ri = db.race.find(tr->race);
                if (ri != db.race.end()) {
                    int sx = (tr->flags & 1) ? 1 : 0;
                    sk = ri->second.skeleton[sx].empty() ? ri->second.skeleton[0] : ri->second.skeleton[sx];
                    if (sk.empty()) sk = "(race without skeleton)";
                    rname = ri->second.edid;
                } else {
                    sk = "(no race)";
                }
            }
            auto &cs = census[sk];
            cs.placements++;
            if (!a.world) cs.interior++;
            else if (a.world == 0x3C) cs.tamriel++;
            cs.races[rname]++;
            race_edid = rname;
        }
        u32 ck = a.world ? osk_rec_grid_key(a.grid_x, a.grid_y) : a.cell;
        cells[a.world][ck].push_back(r->form_id);
        appendf(out.placements_csv, "%08X,%08X,%08X,%X,%08X,%d,%d,%.1f,%.1f,%.1f,%u,%s,%s,", r->form_id, a.base, a.npc, a.world,
                a.cell, a.grid_x, a.grid_y, a.pos[0], a.pos[1], a.pos[2], a.flags, n ? n->edid.c_str() : "", race_edid.c_str());
        if (n)
            for (const auto &p : look_paths[n->form]) out.placements_csv += p + ";";
        out.placements_csv += "\n";
    }

    // NPCs no ACHR places that scripts and quest aliases can make (PlaceActorAtMe: Helgen's headsman and the soldiers
    // round him): the ones a script property (any u32 of a VMAD) or an alias (ALCO) names. Their looks follow the placed
    // ones, in form order, seeded by their own form.
    {
        std::set<u32> made;
        auto take = [&](const Record &r, u32 local) {
            const u32 f = local ? lo.resolve(r.plugin, local) : 0;
            if (f && db.npc.count(f) && !look_done.count(f)) made.insert(f);
            else if (f && db.lvln.count(f)) placed_bases.insert(f);
        };
        for (const Record &r : lo.records()) {
            if (lo.winner(r.form_id) != &r || !lo.read(r, d)) continue;
            for (const auto &s : d.subs()) {
                if (s.type == tag("ALCO") && s.size >= 4) take(r, rd32(s.data));
                else if (s.type == tag("VMAD"))
                    for (size_t o = 0; o + 4 <= s.size; o++) take(r, rd32(s.data + o));
            }
        }
        db.level = pc_level;
        for (u32 f : made) build_look(db.npc.at(f), f);
        appendf(rep, "looks of NPCs only scripts make: %zu\n", made.size());
    }

    // ---- everybody the game may pick (osk_quest_person): their bodies, and every piece they may wear ----
    {
        std::unordered_map<u32, bool> has_gear;  // LVLI -> a weapon or a piece of armour in it
        std::function<bool(u32, int)> gear = [&](u32 f, int depth) -> bool {
            auto l = db.lvli.find(f);
            if (l == db.lvli.end()) return db.armo.count(f) || db.weap.count(f);
            if (auto k = has_gear.find(f); k != has_gear.end()) return k->second;
            has_gear[f] = false;
            bool any = false;
            for (u32 e : l->second.forms) any = (depth < 10 && gear(e, depth + 1)) || any;
            return has_gear[f] = any;
        };
        std::function<void(u32, std::set<u32> &, std::set<u32> &)> leaves = [&](u32 f, std::set<u32> &seen, std::set<u32> &to) {
            if (!seen.insert(f).second) return;
            if (auto l = db.lvln.find(f); l != db.lvln.end()) for (u32 e : l->second.forms) leaves(e, seen, to);
            else if (db.npc.count(f)) to.insert(f);
        };
        // the NPC_ a part of `n` comes from; the list its templates end in (0: none)
        auto part = [&](const Npc *n, u16 flag, u32 *list) {
            *list = 0;
            for (int d = 0; d < 8 && (n->tflags & flag) && n->tplt; d++) {
                auto t = db.npc.find(n->tplt);
                if (t == db.npc.end()) { *list = n->tplt; break; }
                n = &t->second;
            }
            return n;
        };
        std::set<std::pair<u32, u32>> pairs;  // (traits, inventory)
        std::set<u32> who(look_done.begin(), look_done.end()), bodies;
        who.insert(placed_bases.begin(), placed_bases.end());  // (a creature's look is the one its list gave the converter)
        for (u32 f : who) {
            std::set<u32> bases, seen;
            leaves(f, seen, bases);
            for (u32 b : bases) {
                const Npc *n = &db.npc.at(b);
                u32 lt, li;
                const Npc *t = part(n, 0x0001, &lt), *i = part(n, 0x0100, &li);
                if (lt || li) {
                    std::set<u32> e;
                    seen.clear();
                    leaves(lt ? lt : li, seen, e);
                    for (u32 x : e) {
                        u32 none;
                        const Npc *en = &db.npc.at(x);
                        pairs.insert({lt ? part(en, 0x0001, &none)->form : t->form, li ? part(en, 0x0100, &none)->form : i->form});
                    }
                    continue;
                }
                bool levelled = false;
                for (u32 x : i->items) levelled = levelled || (db.lvli.count(x) && gear(x, 0));
                if (auto o = db.otft.find(i->outfit); o != db.otft.end())
                    for (u32 x : o->second) levelled = levelled || db.lvli.count(x);
                if (levelled) pairs.insert({t->form, i->form});
            }
        }
        std::function<void(u32, std::set<u32> &, std::set<u32> &)> items = [&](u32 f, std::set<u32> &seen, std::set<u32> &to) {
            if (!seen.insert(f).second) return;
            if (auto l = db.lvli.find(f); l != db.lvli.end()) for (u32 e : l->second.forms) items(e, seen, to);
            else to.insert(f);
        };
        std::map<u32, std::set<u32>> worn;  // OTFT -> every ARMO it may give
        std::set<std::pair<u32, u32>> dressed;  // (traits, outfit)
        for (auto &pr : pairs) {
            const Npc &t = db.npc.at(pr.first), &inv = db.npc.at(pr.second);
            if (bodies.insert(t.form).second) build_look(t, t.form, true);
            out.gear.insert(inv.form);
            if (!inv.outfit || !db.otft.count(inv.outfit) || !dressed.insert({t.form, inv.outfit}).second) continue;
            auto w = worn.find(inv.outfit);
            if (w == worn.end()) {
                w = worn.emplace(inv.outfit, std::set<u32>()).first;
                std::set<u32> seen;
                for (u32 x : db.otft.at(inv.outfit)) items(x, seen, w->second);
            }
            const int sex = (t.flags & 1) ? 1 : 0;
            for (u32 a : w->second)
                for (u32 ad : db.addons_for(a, t.race)) {
                    const Arma &am = db.arma.at(ad);
                    const std::string m = db.arma_model(am, sex, t.weight);
                    if (m.empty()) continue;
                    const bool shield = (am.biped & 0x200u) && !(am.biped & 0x4u);  // a static NIF on the arm
                    if (!db.has(m)) { S.mesh_paths_missing++; continue; }
                    (shield ? out.worn_static : meshes_needed).insert(m);
                }
        }
        appendf(rep, "people the game picks itself: %zu traits and inventories together, %zu inventories, %d bodies, %zu outfits\n",
                pairs.size(), out.gear.size(), S.bodies, worn.size());
    }

    // ---- payloads ----
    {
        std::vector<std::pair<std::string, CensusRow>> rows(census.begin(), census.end());
        std::stable_sort(rows.begin(), rows.end(), [](auto &x, auto &y) { return x.second.placements > y.second.placements; });
        appendf(rep, "\n== actor placements per skeleton (T-CHARS4) ==\nlevelled creature placements resolved to their own "
                     "creature: %u\n", creature_picks);
        for (auto &rw : rows) {
            appendf(rep, "%6u  (Tamriel %u, interiors %u)  %s  races:", rw.second.placements, rw.second.tamriel,
                    rw.second.interior, rw.first.c_str());
            for (auto &rc : rw.second.races) appendf(rep, " %s=%u", rc.first.c_str(), rc.second);
            appendf(rep, "\n");
        }
    }
    out.payloads.push_back(achr_t.payload(rtab_key(OSK_FOURCC('A', 'C', 'H', 'R')), "records:ACHR"));
    out.payloads.push_back(alvl_t.payload(rtab_key(OSK_FOURCC('A', 'L', 'V', 'L')), "records:ALVL"));
    TableBuilder czon_t(OSK_FOURCC('C', 'Z', 'O', 'N'), 4);
    for (const auto &[cell, zone] : zone_of) czon_t.add(cell, zone);
    out.payloads.push_back(czon_t.payload(rtab_key(OSK_FOURCC('C', 'Z', 'O', 'N')), "records:CZON"));
    out.payloads.push_back(standin_t.payload(rtab_key(OSK_FOURCC('X', 'L', 'I', 'B')), "records:XLIB"));
    out.payloads.push_back(look_t.payload(rtab_key(OSK_FOURCC('N', 'P', 'C', 'A')), "records:NPCA"));
    out.payloads.push_back(body_t.payload(rtab_key(OSK_FOURCC('B', 'O', 'D', 'Y')), "records:BODY"));
    out.payloads.push_back(arma_t.payload(rtab_key(OSK_FOURCC('A', 'R', 'M', 'A')), "records:ARMA"));
    out.payloads.push_back(hdpt_t.payload(rtab_key(OSK_FOURCC('H', 'D', 'P', 'T')), "records:HDPT"));
    for (auto &w : cells) {
        TableBuilder ct(OSK_ACTOR_KIND_CELLS, sizeof(OskRecList));
        ct.key_kind = w.first ? OSK_REC_KEY_GRID : OSK_REC_KEY_FORM_ID;
        for (auto &c : w.second) {
            std::sort(c.second.begin(), c.second.end());
            ct.add(c.first, ct.list(c.second, 1));
        }
        char nm[64];
        std::snprintf(nm, sizeof nm, "records:ACTC:%08X", w.first);
        out.payloads.push_back(ct.payload(osk_synth_key(OSK_ASSET_RECORDS, OSK_ACTOR_KIND_CELLS, w.first, 0), nm));
        S.cell_tables++;
    }
    {
        world::Payload p;
        p.key = rtab_key(OSK_FOURCC('A', 'S', 'T', 'R'));
        p.type = OSK_ASSET_RECORDS;
        p.name = "records:ASTR";
        OskRecTableHeader h{};
        h.magic = OSK_RECORDS_MAGIC;
        h.version = OSK_RECORDS_VERSION;
        h.rec_type = OSK_FOURCC('A', 'S', 'T', 'R');
        h.count = (u32)pool.size();
        h.row_size = 1;
        h.rows_offset = (u32)align_up(sizeof h, 16);
        p.bytes.assign(align_up(h.rows_offset + pool.size(), 16), 0);
        std::memcpy(p.bytes.data(), &h, sizeof h);
        std::memcpy(p.bytes.data() + h.rows_offset, pool.data(), pool.size());
        out.payloads.push_back(std::move(p));
    }
    // what people carry that goes over their clothes, for scripts to put on them (Ulfric's gag; engine/actor/actor.c body_extras)
    for (const auto &[form, n] : db.npc)
        for (u32 item : n.items) {
            auto it = db.armo.find(item);
            if (it == db.armo.end() || (it->second.biped & 0x28Fu)) continue;  // head, hair, body, hands, feet, shield
            for (u32 ad : db.addons_for(item, n.race)) {
                const std::string m = db.arma_model(db.arma.at(ad), (n.flags & 1) ? 1 : 0, n.weight);
                if (!m.empty() && db.has(m)) meshes_needed.insert(m);
            }
        }
    // the gore a beheading shows (the neck stump and the cut under the head; engine/actor/actor.c sever_begin)
    for (const char *g : {"decapitatedneck_1.nif", "decapitatedneckfemale_1.nif", "decapitatedheadgorehumanoidmale_1.nif",
                          "decapitatedheadgorehumanoidfemale_1.nif"})
        meshes_needed.insert(std::string("meshes/actors/character/character assets/") + g);
    out.meshes_needed.assign(meshes_needed.begin(), meshes_needed.end());
    for (const auto &am : db.armo) {
        if (!(am.second.biped & 0x200u) || (am.second.biped & 0x4u)) continue;
        for (u32 ad : am.second.addons) {
            auto ai = db.arma.find(ad);
            if (ai == db.arma.end() || ai->second.model[0].empty()) continue;
            out.shields[am.first] = ai->second.model[0];
            break;
        }
    }

    appendf(rep, "\n== actors (F3) ==\n");
    appendf(rep, "ACHR: %d placed (%d deleted skipped), %d levelled bases, %d initially disabled, %d enabled by default (XESP chain), "
            "%d unresolved bases\n", S.achr, S.achr_deleted, S.achr_levelled, S.achr_disabled, S.achr_enabled, S.achr_unresolved);
    appendf(rep, "XLIB: %u things in the place of one from a levelled list, %u that never come back\n", standins, staying);
    appendf(rep, "ALVL: %d placed with a level modifier or an encounter zone (%d with a zone)\n", S.achr_level, S.achr_zone);
    appendf(rep, "NPCA: %d looks (%d FaceGen heads, %d head-part heads, %d without skeleton, %d without meshes)\n", S.looks,
            S.looks_facegen, S.looks_head_parts, S.looks_no_skeleton, S.looks_no_meshes);
    appendf(rep, "mesh refs %d, unique skinned meshes %zu, paths missing from the BSA listing %d\n", S.mesh_refs,
            out.meshes_needed.size(), S.mesh_paths_missing);
    appendf(rep, "ARMA %d, HDPT %d, per-world actor cell tables %d, ASTR pool %zu bytes\n", S.arma, S.hdpt, S.cell_tables,
            pool.size());
    return true;
}

}  // namespace actors
}  // namespace osk
