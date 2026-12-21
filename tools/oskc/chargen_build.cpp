// T-CHARGEN converter (see chargen_build.h and shared/include/osk/chargen.h).
#include "plugin_list.h"
#include "chargen_build.h"

#include "bsa.h"
#include "dds.h"
#include "esm_reader.h"
#include "pak_read.h"
#include "skin.h"
#include "strings_table.h"
#include "text_encoding.h"
#include "swf.h"
#include "texture_driver.h"
#include "tri.h"
#include "util.h"

#include "common/pak_writer.h"

#include <osk/chargen.h>
#include <osk/hash.h>
#include <osk/mesh.h>
#include <osk/skin.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <functional>
#include <tuple>

namespace oska {

using namespace osk::esm;

namespace {

u32 rd32(const u8 *p) {
    u32 v;
    std::memcpy(&v, p, 4);
    return v;
}
u16 rd16(const u8 *p) {
    u16 v;
    std::memcpy(&v, p, 2);
    return v;
}
f32 rdf(const u8 *p) {
    f32 v;
    std::memcpy(&v, p, 4);
    return v;
}
std::string zstr(const Subrecord &s) { return std::string((const char *)s.data, strnlen((const char *)s.data, s.size)); }
std::string norm_mesh(const std::string &raw) { return raw.empty() ? raw : normalize_asset_path(raw, "meshes/"); }
std::string norm_tex(const std::string &raw) { return raw.empty() ? raw : normalize_asset_path(raw, "textures/"); }

struct TintDef {
    u16 index = 0;
    u8 type = 0;
    std::string mask;
    u16 def = 0xFFFF;
    struct P {
        u32 color = 0;
        f32 value = 0;
        u16 rs = 0;
    };
    std::vector<P> presets;
};

struct RaceSexData {
    std::vector<u32> head, presets, hair, face_sets;
    std::vector<TintDef> tints;
    std::string skeleton;
    std::vector<std::string> skin_models;
};

struct RaceData {
    u32 form = 0, flags = 0, skin = 0;
    std::string edid, name, desc;
    f32 height[2] = {1, 1};
    RaceSexData sex[2];
};

struct PartData {
    u32 form = 0;
    std::string edid, name, model;
    u8 type = 0, flags = 0;
    std::vector<u32> extra;
    std::vector<std::pair<u32, std::string>> tris;  // NAM0 type, NAM1 path
    u32 tnam = 0, cnam = 0, rnam = 0;
    std::vector<u32> races;
};

struct ColorData {
    u32 form = 0, rgba = 0, flags = 0;
    std::string name;
};

struct PresetData {
    u32 form = 0, race = 0, acbs = 0, hclf = 0, ftst = 0;
    std::string edid, name;
    f32 height = 1, weight = 50;
    std::vector<u32> parts;
    f32 nam9[OSK_CG_FACE_MORPHS] = {};
    u32 nama[4] = {};
    f32 qnam[3] = {1, 1, 1};
    struct T {
        u16 tini = 0;
        u32 rgba = 0;
        f32 value = 0;
        u16 tias = 0;
    };
    std::vector<T> tints;
};

struct TxstData {
    std::string tex[8];
};

struct Db {
    LoadOrder lo;
    StringTables st;
    std::map<u32, RaceData> races;
    std::map<u32, PartData> parts;
    std::map<u32, ColorData> colors;
    std::map<u32, PresetData> presets;
    std::map<u32, std::vector<u32>> flst;
    std::map<u32, TxstData> txst;
    std::map<u32, std::array<u32, 2>> arma_txst;  // ARMA -> the skin's texture set (male, female)
    std::map<u32, u32> arma_slots;
    std::map<u32, std::vector<std::string>> arma_models;  // ARMA -> male/female model (2 entries)
    std::map<u32, std::vector<u32>> arma_races;           // ARMA -> RNAM + MODL races
    std::map<u32, std::vector<u32>> armo_addons;
    std::map<std::string, std::string> gmst;  // sRSM*, sMale ... (localized)
    std::map<std::string, std::string> translate;  // $NAME -> NAME

    u32 ref(const Record &r, u32 local) const { return lo.resolve(r.plugin, local); }

    bool load(const ChargenOptions &o) {
        std::string err;
        for (const std::string &p : osk::esm::default_plugins(o.data_dir)) {  // OSKC_PLUGINS or Skyrim + Update
            std::string path = o.data_dir + "/" + p;
            if (!file_exists(path)) continue;
            if (!lo.add_file(path, &err)) {
                std::fprintf(stderr, "osk-chargen: %s\n", err.c_str());
                return false;
            }
            st.load_for_plugin(o.data_dir + "/Strings", p, o.lang);
        }
        lo.set_strings(&st);
        if (!lo.build(&err)) {
            std::fprintf(stderr, "osk-chargen: %s\n", err.c_str());
            return false;
        }
        RecordData d;
        for (const Record &r : lo.records()) {
            if (lo.winner(r.form_id) != &r || r.deleted()) continue;
            u32 t = r.type;
            if (t != tag("RACE") && t != tag("HDPT") && t != tag("CLFM") && t != tag("NPC_") && t != tag("FLST") &&
                t != tag("TXST") && t != tag("GMST") && t != tag("ARMO") && t != tag("ARMA"))
                continue;
            if (!lo.read(r, d)) continue;
            if (t == tag("GMST")) {
                std::string e = d.zstring(tag("EDID"));
                if (e.rfind("sRSM", 0) == 0 || e == "sMale" || e == "sFemale" || e == "sYes" || e == "sNo")
                    gmst[e] = lo.lstring(r, d, tag("DATA"));
            } else if (t == tag("RACE")) {
                parse_race(r, d);
            } else if (t == tag("HDPT")) {
                PartData p;
                p.form = r.form_id;
                p.edid = d.zstring(tag("EDID"));
                p.name = lo.lstring(r, d, tag("FULL"));
                p.model = norm_mesh(d.zstring(tag("MODL")));
                if (const Subrecord *s = d.find(tag("DATA")); s && s->size >= 1) p.flags = s->data[0];
                if (const Subrecord *s = d.find(tag("PNAM")); s && s->size >= 1) p.type = s->data[0];
                u32 nam0 = 0xFFFFFFFFu;
                for (const auto &s : d.subs()) {
                    if (s.type == tag("HNAM") && s.size >= 4) p.extra.push_back(ref(r, rd32(s.data)));
                    else if (s.type == tag("NAM0") && s.size >= 4) nam0 = rd32(s.data);
                    else if (s.type == tag("NAM1")) p.tris.push_back({nam0, norm_mesh(zstr(s))});
                    else if (s.type == tag("TNAM") && s.size >= 4) p.tnam = ref(r, rd32(s.data));
                    else if (s.type == tag("CNAM") && s.size >= 4) p.cnam = ref(r, rd32(s.data));
                    else if (s.type == tag("RNAM") && s.size >= 4) p.rnam = ref(r, rd32(s.data));
                }
                parts[p.form] = std::move(p);
            } else if (t == tag("CLFM")) {
                ColorData c;
                c.form = r.form_id;
                c.name = lo.lstring(r, d, tag("FULL"));
                if (const Subrecord *s = d.find(tag("CNAM")); s && s->size >= 4) c.rgba = rd32(s->data);
                if (const Subrecord *s = d.find(tag("FNAM")); s && s->size >= 4) c.flags = rd32(s->data);
                colors[c.form] = c;
            } else if (t == tag("FLST")) {
                std::vector<u32> v;
                for (const auto &s : d.subs())
                    if (s.type == tag("LNAM") && s.size >= 4) v.push_back(ref(r, rd32(s.data)));
                flst[r.form_id] = std::move(v);
            } else if (t == tag("TXST")) {
                TxstData x;
                static const char *kT[8] = {"TX00", "TX01", "TX02", "TX03", "TX04", "TX05", "TX06", "TX07"};
                for (int i = 0; i < 8; i++) {
                    u32 tg = (u32)kT[i][0] | ((u32)kT[i][1] << 8) | ((u32)kT[i][2] << 16) | ((u32)kT[i][3] << 24);
                    if (const Subrecord *s = d.find(tg)) x.tex[i] = norm_tex(zstr(*s));
                }
                txst[r.form_id] = x;
            } else if (t == tag("ARMO")) {
                std::vector<u32> v;
                for (const auto &s : d.subs())
                    if (s.type == tag("MODL") && s.size >= 4) v.push_back(ref(r, rd32(s.data)));
                armo_addons[r.form_id] = std::move(v);
            } else if (t == tag("ARMA")) {
                arma_models[r.form_id] = {norm_mesh(d.zstring(tag("MOD2"))), norm_mesh(d.zstring(tag("MOD3")))};
                std::vector<u32> rs;
                if (const Subrecord *s = d.find(tag("RNAM")); s && s->size >= 4) rs.push_back(ref(r, rd32(s->data)));
                for (const auto &s : d.subs())
                    if (s.type == tag("MODL") && s.size >= 4) rs.push_back(ref(r, rd32(s.data)));
                arma_races[r.form_id] = std::move(rs);
                for (int i = 0; i < 2; i++)
                    if (const Subrecord *s = d.find(i ? tag("NAM1") : tag("NAM0")); s && s->size >= 4) arma_txst[r.form_id][i] = ref(r, rd32(s->data));
                if (const Subrecord *s = d.find(tag("BODT")); s && s->size >= 4) arma_slots[r.form_id] = rd32(s->data);
                else if (const Subrecord *s2 = d.find(tag("BOD2")); s2 && s2->size >= 4) arma_slots[r.form_id] = rd32(s2->data);
            } else if (t == tag("NPC_")) {
                const Subrecord *acbs = d.find(tag("ACBS"));
                if (!acbs || acbs->size < 4 || !(rd32(acbs->data) & 0x4)) continue; /* chargen presets only */
                PresetData p;
                p.form = r.form_id;
                p.acbs = rd32(acbs->data);
                p.edid = d.zstring(tag("EDID"));
                p.name = lo.lstring(r, d, tag("FULL"));
                if (const Subrecord *s = d.find(tag("RNAM")); s && s->size >= 4) p.race = ref(r, rd32(s->data));
                if (const Subrecord *s = d.find(tag("HCLF")); s && s->size >= 4) p.hclf = ref(r, rd32(s->data));
                if (const Subrecord *s = d.find(tag("FTST")); s && s->size >= 4) p.ftst = ref(r, rd32(s->data));
                d.get(tag("NAM6"), p.height);
                d.get(tag("NAM7"), p.weight);
                if (const Subrecord *s = d.find(tag("NAM9")))
                    for (u32 i = 0; i < OSK_CG_FACE_MORPHS && i * 4 + 4 <= s->size; i++) p.nam9[i] = rdf(s->data + i * 4);
                if (const Subrecord *s = d.find(tag("NAMA")))
                    for (u32 i = 0; i < 4 && i * 4 + 4 <= s->size; i++) p.nama[i] = rd32(s->data + i * 4);
                if (const Subrecord *s = d.find(tag("QNAM")); s && s->size >= 12)
                    for (int i = 0; i < 3; i++) p.qnam[i] = rdf(s->data + i * 4);
                PresetData::T cur;
                bool have = false;
                for (const auto &s : d.subs()) {
                    if (s.type == tag("PNAM") && s.size >= 4) p.parts.push_back(ref(r, rd32(s.data)));
                    else if (s.type == tag("TINI") && s.size >= 2) {
                        if (have) p.tints.push_back(cur);
                        cur = PresetData::T();
                        cur.tini = rd16(s.data);
                        have = true;
                    } else if (s.type == tag("TINC") && s.size >= 4) cur.rgba = rd32(s.data);
                    else if (s.type == tag("TINV") && s.size >= 4) cur.value = (f32)(s32)rd32(s.data) / 100.f;
                    else if (s.type == tag("TIAS") && s.size >= 2) cur.tias = rd16(s.data);
                }
                if (have) p.tints.push_back(cur);
                presets[p.form] = std::move(p);
            }
        }
        for (auto &kv : parts)
            if (kv.second.rnam) kv.second.races = flst[kv.second.rnam];
        // UI words from the Interface translation file (UTF-16)
        std::vector<u8> tr;
        if (read_file(o.data_dir + "/Interface/Translate_" + o.lang + ".txt", tr) ||
            read_file(o.data_dir + "/Interface/translate_" + o.lang + ".txt", tr)) {
            parse_translate(tr, translate);
        }
        return true;
    }

    void parse_race(const Record &r, const RecordData &d) {
        RaceData x;
        x.form = r.form_id;
        x.edid = d.zstring(tag("EDID"));
        x.name = lo.lstring(r, d, tag("FULL"));
        x.desc = lo.lstring(r, d, tag("DESC"));
        if (const Subrecord *s = d.find(tag("DATA")); s && s->size >= 36) {
            x.height[0] = rdf(s->data + 16);
            x.height[1] = rdf(s->data + 20);
            x.flags = rd32(s->data + 32);
        }
        if (const Subrecord *s = d.find(tag("WNAM")); s && s->size >= 4) x.skin = ref(r, rd32(s->data));
        int sex = -1;
        bool head = false, got[2] = {false, false};
        TintDef *tint = nullptr;
        for (const auto &s : d.subs()) {
            u32 t = s.type;
            if (t == tag("NAM0")) {
                head = true;
                sex = -1;
                tint = nullptr;
            } else if (t == tag("MNAM")) {
                sex = 0;
                tint = nullptr;
            } else if (t == tag("FNAM")) {
                sex = 1;
                tint = nullptr;
            } else if (!head && t == tag("ANAM") && sex >= 0 && !got[sex]) {
                x.sex[sex].skeleton = norm_mesh(zstr(s));
                got[sex] = true;
            } else if (head && sex >= 0) {
                RaceSexData &rs = x.sex[sex];
                if (t == tag("HEAD") && s.size >= 4) rs.head.push_back(ref(r, rd32(s.data)));
                else if ((t == tag("RPRM") || t == tag("RPRF")) && s.size >= 4) rs.presets.push_back(ref(r, rd32(s.data)));
                else if ((t == tag("AHCM") || t == tag("AHCF")) && s.size >= 4) rs.hair.push_back(ref(r, rd32(s.data)));
                else if ((t == tag("FTSM") || t == tag("FTSF")) && s.size >= 4) rs.face_sets.push_back(ref(r, rd32(s.data)));
                else if (t == tag("TINI") && s.size >= 2) {
                    rs.tints.push_back(TintDef());
                    tint = &rs.tints.back();
                    tint->index = rd16(s.data);
                } else if (tint && t == tag("TINT")) tint->mask = norm_tex(zstr(s));
                else if (tint && t == tag("TINP") && s.size >= 2) tint->type = (u8)rd16(s.data);
                else if (tint && t == tag("TIND") && s.size >= 4) tint->def = (u16)rd32(s.data);
                else if (tint && t == tag("TINC") && s.size >= 4) {
                    tint->presets.push_back(TintDef::P());
                    tint->presets.back().color = ref(r, rd32(s.data));
                } else if (tint && t == tag("TINV") && s.size >= 4 && !tint->presets.empty())
                    tint->presets.back().value = rdf(s.data);
                else if (tint && t == tag("TIRS") && s.size >= 2 && !tint->presets.empty())
                    tint->presets.back().rs = rd16(s.data);
            }
        }
        races[x.form] = std::move(x);
    }

    // A skin model's slots and the race's own textures: "path|slots|diffuse|normal|sk & s" (osk/chargen.h, skins).
    std::string skin_entry(const RaceData &r, int sex, const std::string &path, std::set<std::string> &textures) {
        for (u32 a : armo_addons[r.skin]) {
            const auto &rs = arma_races[a];
            const auto &mo = arma_models[a];
            if (std::find(rs.begin(), rs.end(), r.form) == rs.end() || (mo[sex].empty() ? mo[sex ^ 1] : mo[sex]) != path) continue;
            auto tx = txst.find(arma_txst.count(a) ? arma_txst[a][sex] : 0);
            std::string d, n, s;
            if (tx != txst.end() && !tx->second.tex[0].empty() && !tx->second.tex[1].empty()) {
                d = tx->second.tex[0], n = tx->second.tex[1];
                if (!tx->second.tex[2].empty() || !tx->second.tex[7].empty()) s = subspec_path(tx->second.tex[2], tx->second.tex[7]);
                for (auto &x : {d, n, s}) if (!x.empty()) textures.insert(x);
            }
            return fmt("%s\t%x\t%s\t%s\t%s", path.c_str(), arma_slots[a], d.c_str(), n.c_str(), s.c_str());
        }
        return path;
    }

    std::vector<std::string> skin_models(const RaceData &r, int sex) {
        std::vector<std::string> out;
        auto it = armo_addons.find(r.skin);
        if (it == armo_addons.end()) return out;
        for (u32 a : it->second) {
            auto m = arma_models.find(a);
            if (m == arma_models.end()) continue;
            const auto &rs = arma_races[a];
            if (std::find(rs.begin(), rs.end(), r.form) == rs.end()) continue;
            std::string p = m->second[sex].empty() ? m->second[sex ^ 1] : m->second[sex];
            if (!p.empty() && std::find(out.begin(), out.end(), p) == out.end()) out.push_back(p);
        }
        return out;
    }

    // Playable head parts valid for (race, sex) of a type, with the RACE default ones first.
    bool part_valid(const PartData &p, u32 race, int sex) const {
        if (!(p.flags & OSK_CG_HPF_PLAYABLE)) return false;
        if (!(p.flags & (sex ? OSK_CG_HPF_FEMALE : OSK_CG_HPF_MALE))) return false;
        return std::find(p.races.begin(), p.races.end(), race) != p.races.end();
    }
};

const char *kPartType[] = {"misc", "face", "eyes", "hair", "facial hair", "scar", "brows"};

}  // namespace

bool chargen_dump(const ChargenOptions &o) {
    Db db;
    if (!db.load(o)) return false;
    for (auto &kv : db.gmst) std::printf("GMST %s = \"%s\"\n", kv.first.c_str(), kv.second.c_str());
    for (auto &kv : db.races) {
        const RaceData &r = kv.second;
        if (!(r.flags & 1)) continue;
        std::printf("RACE %08x %s \"%s\" flags %08x height %.2f/%.2f skin %08x\n  desc: %.100s\n", r.form, r.edid.c_str(),
                    r.name.c_str(), r.flags, r.height[0], r.height[1], r.skin, r.desc.c_str());
        for (int s = 0; s < 2; s++) {
            const RaceSexData &rs = r.sex[s];
            std::printf("  %s skeleton %s head", s ? "F" : "M", rs.skeleton.c_str());
            for (u32 h : rs.head) {
                auto p = db.parts.find(h);
                std::printf(" %08x(%s)", h, p != db.parts.end() ? p->second.edid.c_str() : "?");
            }
            std::printf("\n    presets %zu hair colours %zu face sets %zu tints %zu skin:", rs.presets.size(), rs.hair.size(),
                        rs.face_sets.size(), rs.tints.size());
            for (auto &m : db.skin_models(r, s)) std::printf(" %s", m.c_str());
            std::printf("\n");
            for (auto &t : rs.tints)
                std::printf("    tint %u type %u %s presets %zu default %u\n", t.index, t.type, t.mask.c_str(), t.presets.size(),
                            t.def);
        }
    }
    size_t playable = 0;
    for (auto &kv : db.parts) {
        const PartData &p = kv.second;
        if (!(p.flags & 1)) continue;
        playable++;
        std::printf("HDPT %08x %-28s %-11s flags %02x races %zu extra %zu model %s", p.form, p.edid.c_str(),
                    kPartType[p.type < 7 ? p.type : 0], p.flags, p.races.size(), p.extra.size(), p.model.c_str());
        for (auto &t : p.tris) std::printf(" tri%u:%s", t.first, t.second.c_str());
        std::printf("\n");
    }
    std::printf("playable head parts %zu of %zu\n", playable, db.parts.size());
    for (auto &kv : db.presets) {
        const PresetData &p = kv.second;
        std::printf("PRESET %08x %s race %08x %s nama %u %u %u %u tints %zu parts %zu\n", p.form, p.edid.c_str(), p.race,
                    (p.acbs & 1) ? "F" : "M", p.nama[0], p.nama[1], p.nama[2], p.nama[3], p.tints.size(), p.parts.size());
    }
    return true;
}

namespace {

// Output index builder: string pool + u32 list pool.
struct IndexWriter {
    std::string strings = std::string(1, '\0');
    std::map<std::string, u32> str_ids;
    std::vector<u32> list;
    u32 str(const std::string &s) {
        if (s.empty()) return 0;
        auto it = str_ids.find(s);
        if (it != str_ids.end()) return it->second;
        u32 off = (u32)strings.size();
        strings += s;
        strings.push_back('\0');
        str_ids[s] = off;
        return off;
    }
    u32 push(const std::vector<u32> &v) {
        u32 f = (u32)list.size();
        list.insert(list.end(), v.begin(), v.end());
        return f;
    }
};

u32 f32_bits(f32 f) {
    u32 v;
    std::memcpy(&v, &f, 4);
    return v;
}

// Dequantised OSKM vertex positions + uvs of a converted skinned payload.
bool oskm_vertices(const std::vector<u8> &pl, std::vector<f32> &pos, std::vector<f32> &uv) {
    if (pl.size() < sizeof(OskMeshHeader)) return false;
    OskMeshHeader h;
    std::memcpy(&h, pl.data(), sizeof h);
    if (h.magic != OSK_MESH_MAGIC || (u64)h.vertex_offset + (u64)h.vertex_count * h.vertex_stride > pl.size()) return false;
    pos.resize((size_t)h.vertex_count * 3);
    uv.resize((size_t)h.vertex_count * 2);
    for (u32 v = 0; v < h.vertex_count; v++) {
        const u8 *p = pl.data() + h.vertex_offset + (size_t)v * h.vertex_stride;
        s16 q[3];
        u16 t[2];
        std::memcpy(q, p, 6);
        std::memcpy(t, p + 12, 4);
        for (int a = 0; a < 3; a++) pos[v * 3 + a] = q[a] * h.pos_scale[a] + h.pos_bias[a];
        uv[v * 2] = f16_to_f32(t[0]);
        uv[v * 2 + 1] = f16_to_f32(t[1]);
    }
    return true;
}

// Nearest .tri vertex for every OSKM vertex (uniform grid over the .tri vertices; ties broken by uv).
std::vector<u16> match_vertices(const std::vector<f32> &pos, const std::vector<f32> &uv, const TriFile &tri, f32 &max_err,
                                u32 &unmatched, u32 *loose = nullptr) {
    const f32 cell = 2.f;
    std::map<std::tuple<int, int, int>, std::vector<u32>> grid;
    auto key = [&](f32 x, f32 y, f32 z) {
        return std::make_tuple((int)std::floor(x / cell), (int)std::floor(y / cell), (int)std::floor(z / cell));
    };
    for (u32 i = 0; i < tri.vertex_count; i++) grid[key(tri.pos[i * 3], tri.pos[i * 3 + 1], tri.pos[i * 3 + 2])].push_back(i);
    bool tri_uv = tri.uv.size() == (size_t)tri.vertex_count * 2;
    u32 n = (u32)(pos.size() / 3);
    std::vector<u16> remap(n, 0xFFFF);
    max_err = 0;
    unmatched = 0;
    for (u32 v = 0; v < n; v++) {
        f32 x = pos[v * 3], y = pos[v * 3 + 1], z = pos[v * 3 + 2];
        auto k = key(x, y, z);
        f32 best = 1e30f;
        u32 bi = 0xFFFFFFFFu;
        for (int dx = -1; dx <= 1; dx++)
            for (int dy = -1; dy <= 1; dy++)
                for (int dz = -1; dz <= 1; dz++) {
                    auto it = grid.find(std::make_tuple(std::get<0>(k) + dx, std::get<1>(k) + dy, std::get<2>(k) + dz));
                    if (it == grid.end()) continue;
                    for (u32 i : it->second) {
                        f32 ex = tri.pos[i * 3] - x, ey = tri.pos[i * 3 + 1] - y, ez = tri.pos[i * 3 + 2] - z;
                        f32 d = ex * ex + ey * ey + ez * ez;
                        if (tri_uv) {
                            f32 du = tri.uv[i * 2] - uv[v * 2], dv = (1.f - tri.uv[i * 2 + 1]) - uv[v * 2 + 1];
                            f32 du2 = tri.uv[i * 2] - uv[v * 2], dv2 = tri.uv[i * 2 + 1] - uv[v * 2 + 1];
                            d += 1e-4f * std::min(du * du + dv * dv, du2 * du2 + dv2 * dv2);
                        }
                        if (d < best) {
                            best = d;
                            bi = i;
                        }
                    }
                }
        if (bi == 0xFFFFFFFFu || bi > 0xFFFE || best > 0.25f * 0.25f) {
            unmatched++;
            continue;
        }
        remap[v] = (u16)bi;
        if (loose && best > 0.05f * 0.05f) (*loose)++;
        max_err = std::max(max_err, std::sqrt(best));
    }
    return remap;
}

struct ModelOut {
    std::string path;
    bool ok = false;
    std::string err;
    SkinResult skin;
    std::vector<u8> morph;  // OskCgMorphHeader payload (empty = no morphs)
    u32 vertex_count = 0, morphs = 0, unmatched = 0, loose = 0;
    f32 match_err = 0;
    std::vector<f32> uv;  // OSKM uvs (tint sampling)
    std::vector<std::pair<u32, std::string>> tris;
    bool head_part = true;
};

// Greyscale tint mask -> sampler.
struct Mask {
    u32 w = 0, h = 0;
    std::vector<u8> v;
    bool load(const BsaSet &bsa, const std::string &path) {
        std::vector<u8> d;
        if (!bsa.extract(path, d)) return false;
        SwfBitmap bm;
        std::string err;
        if (!swf_decode_dds(d.data(), d.size(), bm, err)) return false;
        w = bm.w;
        h = bm.h;
        v.resize((size_t)w * h);
        for (size_t i = 0; i < v.size(); i++) {
            const u8 *p = &bm.rgba[i * 4];
            u32 l = (p[0] * 77u + p[1] * 150u + p[2] * 29u) >> 8;
            v[i] = (u8)l;
        }
        return true;
    }
    // Box average over a footprint of 1/64 of the texture around uv (blurred like a low mip).
    u8 sample(f32 u, f32 t) const {
        if (!w) return 0;
        u -= std::floor(u);
        t -= std::floor(t);
        int cx = (int)(u * w), cy = (int)(t * h), r = (int)std::max(1u, w / 128);
        u32 sum = 0, n = 0;
        for (int y = cy - r; y <= cy + r; y++)
            for (int x = cx - r; x <= cx + r; x++) {
                int xx = std::min(std::max(x, 0), (int)w - 1), yy = std::min(std::max(y, 0), (int)h - 1);
                sum += v[(size_t)yy * w + xx];
                n++;
            }
        return (u8)(sum / n);
    }
};

}  // namespace

bool chargen_build(const ChargenOptions &o, ChargenResult &out) {
    Db db;
    if (!db.load(o)) return false;
    BsaSet meshes;
    std::string err;
    if (!meshes.open_data_dir(o.data_dir, {"Meshes"}, &err)) {
        std::fprintf(stderr, "osk-chargen: %s\n", err.c_str());
        return false;
    }
    BsaSet texbsa;
    texbsa.open_data_dir(o.data_dir, {"Textures"}, &err);
    std::string rep;
    // ---- playable races (sorted by name, as the game lists them) ----
    std::vector<const RaceData *> races;
    for (auto &kv : db.races)
        if (kv.second.flags & 1) races.push_back(&kv.second);
    std::sort(races.begin(), races.end(), [](const RaceData *a, const RaceData *b) { return a->name < b->name; });
    // ---- head parts: everything valid for a playable race + defaults + preset parts + extras ----
    std::set<u32> want_parts;
    std::function<void(u32)> add_part = [&](u32 f) {
        auto it = db.parts.find(f);
        if (it == db.parts.end() || !want_parts.insert(f).second) return;
        for (u32 e : it->second.extra) add_part(e);
    };
    for (auto &kv : db.parts)
        for (const RaceData *r : races)
            for (int s = 0; s < 2; s++)
                if (db.part_valid(kv.second, r->form, s)) add_part(kv.first);
    std::vector<u32> preset_forms;
    for (const RaceData *r : races)
        for (int s = 0; s < 2; s++) {
            for (u32 h : r->sex[s].head) add_part(h);
            for (u32 p : r->sex[s].presets) {
                auto it = db.presets.find(p);
                if (it == db.presets.end()) continue;
                if (std::find(preset_forms.begin(), preset_forms.end(), p) == preset_forms.end()) preset_forms.push_back(p);
                for (u32 h : it->second.parts) add_part(h);
            }
        }
    // ---- models: unique meshes of the wanted parts + race skins ----
    std::map<std::string, ModelOut> models;
    for (u32 f : want_parts) {
        const PartData &p = db.parts[f];
        if (p.model.empty()) continue;
        ModelOut &m = models[p.model];
        m.path = p.model;
        for (auto &t : p.tris)
            if ((t.first == 0 || t.first == 2) &&
                std::find(m.tris.begin(), m.tris.end(), t) == m.tris.end())
                m.tris.push_back(t);
    }
    std::set<std::string> skin_paths;
    for (const RaceData *r : races)
        for (int s = 0; s < 2; s++)
            for (auto &m : db.skin_models(*r, s)) {
                skin_paths.insert(m);
                if (m.size() > 6 && m.compare(m.size() - 6, 6, "_1.nif") == 0) {
                    std::string m0 = m;
                    m0[m0.size() - 5] = '0';
                    if (meshes.find(m0)) skin_paths.insert(m0);
                }
            }
    // the arms seen in first person that player_skin.osk has not
    for (const char *f : {"1stpersonmalehandsargonian", "1stpersonfemalehandsargonian", "1stpersonfemalehands", "1stpersonfemalebody"})
        for (const char *w : {"_0.nif", "_1.nif"}) {
            std::string sp = std::string("meshes/actors/character/character assets/") + f + w;
            if (meshes.find(sp)) skin_paths.insert(sp);
        }
    for (auto &sp : skin_paths) {
        if (models.count(sp)) continue;
        ModelOut &m = models[sp];
        m.path = sp;
        m.head_part = false;
    }
    // skeleton binding (anims.osk OSKS), like osk-skin
    std::string anims = o.anims_pak.empty() ? default_out_dir() + "/anims.osk" : o.anims_pak;
    PakReader anims_pak;
    bool have_anims = anims_pak.open(anims, &err);
    std::map<std::string, SkelBinding> bindings;
    auto skeleton_for = [](const std::string &p) {
        bool beast = p.find("argonian") != std::string::npos || p.find("khajiit") != std::string::npos;
        bool female = p.find("female") != std::string::npos;
        if (beast)
            return std::string(female ? "meshes/actors/character/character assets female/skeletonbeast_female.nif"
                                      : "meshes/actors/character/character assets/skeletonbeast.nif");
        return std::string(female ? "meshes/actors/character/character assets female/skeleton_female.nif"
                                  : "meshes/actors/character/character assets/skeleton.nif");
    };
    if (have_anims)
        for (const char *sp : {"meshes/actors/character/character assets/skeleton.nif",
                               "meshes/actors/character/character assets female/skeleton_female.nif",
                               "meshes/actors/character/character assets/skeletonbeast.nif",
                               "meshes/actors/character/character assets female/skeletonbeast_female.nif"}) {
            std::string hk = std::string(sp, strlen(sp) - 4) + ".hkx";
            u64 key = osk_path_key(hk.c_str());
            std::vector<u8> pd;
            SkelBinding sb;
            std::string pe;
            if (anims_pak.read(key, pd, &pe) && parse_osks(pd.data(), pd.size(), key, sb, pe)) bindings[sp] = std::move(sb);
        }
    std::vector<ModelOut *> mlist;
    for (auto &kv : models) mlist.push_back(&kv.second);
    parallel_for(mlist.size(), o.threads, [&](size_t i) {
        ModelOut &m = *mlist[i];
        std::vector<u8> d;
        if (!meshes.extract(m.path, d, &m.err)) return;
        SkinOptions so;
        auto b = bindings.find(skeleton_for(m.path));
        if (b != bindings.end()) so.skel_binding = &b->second;
        if (!convert_skinned_nif(d.data(), d.size(), m.path, so, m.skin, m.err)) return;
        std::vector<f32> pos;
        if (!oskm_vertices(m.skin.payload, pos, m.uv)) {
            m.err = "bad OSKM";
            return;
        }
        m.vertex_count = (u32)(pos.size() / 3);
        m.ok = true;
        if (m.tris.empty()) return;
        // morphs: race (NAM0 0) + chargen (NAM0 2) .tri files; all must share the base vertex set
        std::vector<OskCgMorph> mor;
        std::vector<OskCgDelta> deltas;
        std::vector<u16> remap;
        u32 src_n = 0;
        for (auto &t : m.tris) {
            std::vector<u8> td;
            TriFile tri;
            std::string te;
            if (!meshes.extract(t.second, td, &te) || !tri_parse(td.data(), td.size(), tri, te)) {
                m.err += "tri " + t.second + ": " + te + "; ";
                continue;
            }
            if (remap.empty()) {
                remap = match_vertices(pos, m.uv, tri, m.match_err, m.unmatched, &(m.loose = 0));
                src_n = tri.vertex_count;
                if (m.unmatched * 10 > m.vertex_count && tri.vertex_count) {
                    // the shape sits under a translated node (heads: z ~ 120): align the bounding-box centres when the
                    // extents agree (pure translation), then match again
                    f32 a0[3], a1[3], b0[3], b1[3];
                    for (int k = 0; k < 3; k++) a0[k] = b0[k] = 1e30f, a1[k] = b1[k] = -1e30f;
                    for (size_t v = 0; v < pos.size() / 3; v++)
                        for (int k = 0; k < 3; k++) a0[k] = std::min(a0[k], pos[v * 3 + k]), a1[k] = std::max(a1[k], pos[v * 3 + k]);
                    for (u32 v = 0; v < tri.vertex_count; v++)
                        for (int k = 0; k < 3; k++)
                            b0[k] = std::min(b0[k], tri.pos[v * 3 + k]), b1[k] = std::max(b1[k], tri.pos[v * 3 + k]);
                    bool same = true;
                    for (int k = 0; k < 3; k++) same = same && std::fabs((a1[k] - a0[k]) - (b1[k] - b0[k])) < 0.01f * (a1[k] - a0[k]) + 0.01f;
                    if (same) {
                        TriFile moved = tri;
                        for (u32 v = 0; v < tri.vertex_count; v++)
                            for (int k = 0; k < 3; k++) moved.pos[v * 3 + k] += ((a0[k] + a1[k]) - (b0[k] + b1[k])) * 0.5f;
                        remap = match_vertices(pos, m.uv, moved, m.match_err, m.unmatched, &(m.loose = 0));
                        // refine: mean residual of the matched vertices
                        double sum[3] = {0, 0, 0};
                        u32 n = 0;
                        for (size_t v = 0; v < remap.size(); v++)
                            if (remap[v] != 0xFFFF) {
                                for (int k = 0; k < 3; k++) sum[k] += pos[v * 3 + k] - moved.pos[remap[v] * 3 + k];
                                n++;
                            }
                        if (n) {
                            for (u32 v = 0; v < tri.vertex_count; v++)
                                for (int k = 0; k < 3; k++) moved.pos[v * 3 + k] += (f32)(sum[k] / n);
                            remap = match_vertices(pos, m.uv, moved, m.match_err, m.unmatched, &(m.loose = 0));
                        }
                    }
                }
            } else if (tri.vertex_count != src_n) {
                m.err += "tri " + t.second + ": vertex count differs; ";
                continue;
            }
            for (auto &tm : tri.morphs) {
                OskCgMorph om{};
                snprintf(om.name, sizeof om.name, "%s", tm.name.c_str());
                om.kind = (u8)t.first;
                om.scale = tm.scale;
                om.first_delta = (u32)deltas.size();
                for (u32 v = 0; v < tri.vertex_count && v < 0xFFFF; v++) {
                    const s16 *dd = &tm.delta[v * 3];
                    if (!dd[0] && !dd[1] && !dd[2]) continue;
                    OskCgDelta od{(u16)v, {dd[0], dd[1], dd[2]}};
                    deltas.push_back(od);
                }
                om.delta_count = (u32)deltas.size() - om.first_delta;
                mor.push_back(om);
            }
        }
        if (mor.empty()) return;
        std::sort(mor.begin(), mor.end(), [](const OskCgMorph &a, const OskCgMorph &b) { return strcmp(a.name, b.name) < 0; });
        OskCgMorphHeader h{};
        h.magic = OSK_CG_MORPH_MAGIC;
        h.version = OSK_CG_VERSION;
        h.morph_count = (u16)mor.size();
        h.src_vertex_count = src_n;
        h.out_vertex_count = m.vertex_count;
        h.match_max_err = m.match_err;
        std::vector<u8> &pl = m.morph;
        pl.resize(sizeof h);
        auto app = [&](const void *p, size_t n) {
            while (pl.size() % 4) pl.push_back(0);
            u32 off = (u32)pl.size();
            pl.insert(pl.end(), (const u8 *)p, (const u8 *)p + n);
            return off;
        };
        h.remap_off = app(remap.data(), remap.size() * 2);
        h.morphs_off = app(mor.data(), mor.size() * sizeof(OskCgMorph));
        h.deltas_off = app(deltas.data(), deltas.size() * sizeof(OskCgDelta));
        h.delta_count = (u32)deltas.size();
        std::memcpy(pl.data(), &h, sizeof h);
        m.morphs = (u32)mor.size();
    });
    // ---- write ----
    osk::PakWriter pak;
    if (!pak.open(o.out_pak)) {
        std::fprintf(stderr, "osk-chargen: cannot create %s\n", o.out_pak.c_str());
        return false;
    }
    std::set<std::string> textures;
    for (auto &kv : models) {
        ModelOut &m = kv.second;
        if (!m.ok) {
            out.failed++;
            rep += fmt("FAILED %s: %s\n", m.path.c_str(), m.err.c_str());
            continue;
        }
        u32 id = (u32)osk_path_key(m.path.c_str());
        if (m.head_part) pak.add(osk_cg_mesh_key(id), OSK_ASSET_MESH, m.skin.payload.data(), m.skin.payload.size(), "cg:" + m.path);
        else pak.add(osk_path_key(m.path.c_str()), OSK_ASSET_MESH, m.skin.payload.data(), m.skin.payload.size(), m.path);
        out.meshes++;
        for (auto &t : m.skin.textures) textures.insert(t);
        if (!m.morph.empty()) {
            pak.add(osk_cg_morph_key(id), OSK_ASSET_RECORDS, m.morph.data(), m.morph.size(), "cgmorph:" + m.path);
            out.morph_payloads++;
        }
        rep += fmt("model %-90s verts %5u morphs %3u unmatched %u loose(>0.05) %u match err %.4f %s%s\n", m.path.c_str(), m.vertex_count,
                   m.morphs, m.unmatched, m.loose, m.match_err, m.head_part ? "" : "(skin) ", m.err.c_str());
    }
    IndexWriter iw;
    // colours referenced
    std::set<u32> color_forms;
    for (const RaceData *r : races)
        for (int s = 0; s < 2; s++) {
            for (u32 c : r->sex[s].hair) color_forms.insert(c);
            for (auto &t : r->sex[s].tints)
                for (auto &p : t.presets) color_forms.insert(p.color);
        }
    for (u32 pf : preset_forms)
        if (db.presets[pf].hclf) color_forms.insert(db.presets[pf].hclf);
    for (u32 f : want_parts)
        if (db.parts[f].cnam) color_forms.insert(db.parts[f].cnam);
    std::vector<OskCgColor> colors;
    std::map<u32, u32> color_index;
    for (u32 c : color_forms) {
        auto it = db.colors.find(c);
        if (it == db.colors.end()) continue;
        color_index[c] = (u32)colors.size();
        OskCgColor oc{};
        oc.form = c;
        oc.rgba = it->second.rgba;
        oc.name = iw.str(it->second.name);
        oc.flags = it->second.flags;
        colors.push_back(oc);
    }
    std::map<u32, u32> preset_index;
    for (u32 i = 0; i < preset_forms.size(); i++) preset_index[preset_forms[i]] = i;
    // parts
    std::vector<OskCgPart> parts;
    for (u32 f : want_parts) {
        const PartData &p = db.parts[f];
        OskCgPart op{};
        op.form = f;
        op.name = iw.str(p.name);
        op.edid = iw.str(p.edid);
        op.model = iw.str(p.model);
        op.type = p.type;
        op.flags = p.flags & 0x7F;
        op.extra_count = (u16)p.extra.size();
        op.extra_first = iw.push(p.extra);
        op.races_count = (u32)p.races.size();
        op.races_first = iw.push(p.races);
        op.texture_set = p.tnam;
        op.color = p.cnam;
        op.model_id = (u32)osk_path_key(p.model.c_str());
        auto m = models.find(p.model);
        if (m != models.end() && m->second.ok) {
            op.flags |= OSK_CG_HPF_HAS_MESH;
            op.vertex_count = m->second.vertex_count;
        }
        auto tx = db.txst.find(p.tnam);
        if (tx != db.txst.end()) {
            if (!tx->second.tex[0].empty()) {
                op.diffuse_key = osk_path_key(tx->second.tex[0].c_str());
                textures.insert(tx->second.tex[0]);
            }
            if (!tx->second.tex[1].empty()) {
                op.normal_key = osk_path_key(tx->second.tex[1].c_str());
                textures.insert(tx->second.tex[1]);
            }
        }
        parts.push_back(op);
    }
    // races + tints + tint samples
    std::vector<OskCgRace> orace;
    std::vector<OskCgTint> tints;
    for (const RaceData *r : races) {
        OskCgRace x{};
        x.form = r->form;
        x.flags = r->flags;
        x.name = iw.str(r->name);
        x.desc = iw.str(r->desc);
        x.edid = iw.str(r->edid);
        for (int s = 0; s < 2; s++) {
            const RaceSexData &rs = r->sex[s];
            OskCgRaceSex &xs = x.sex[s];
            xs.parts_count = (u32)rs.head.size();
            xs.parts_first = iw.push(rs.head);
            std::vector<u32> pv, hv, sk;
            for (u32 p : rs.presets)
                if (preset_index.count(p)) pv.push_back(preset_index[p]);
            for (u32 c : rs.hair)
                if (color_index.count(c)) hv.push_back(color_index[c]);
            xs.presets_count = (u32)pv.size();
            xs.presets_first = iw.push(pv);
            xs.hair_count = (u32)hv.size();
            xs.hair_first = iw.push(hv);
            xs.face_sets_count = (u32)rs.face_sets.size();
            xs.face_sets_first = iw.push(rs.face_sets);
            for (auto &m : db.skin_models(*r, s)) sk.push_back(iw.str(db.skin_entry(*r, s, m, textures)));
            xs.skin_count = (u32)sk.size();
            xs.skin_first = iw.push(sk);
            xs.height = r->height[s];
            xs.skeleton_key = osk_path_key(rs.skeleton.c_str());
            for (u32 h : rs.head)
                if (db.parts.count(h) && db.parts[h].type == OSK_CG_HP_FACE) xs.face_part = h;
            xs.tints_first = (u32)tints.size();
            xs.tints_count = (u32)rs.tints.size();
            for (auto &t : rs.tints) {
                OskCgTint ot{};
                ot.mask = iw.str(t.mask);
                ot.index = t.index;
                ot.type = t.type;
                ot.default_preset = t.def < t.presets.size() ? t.def : 0xFFFF;
                std::vector<u32> pl;
                for (auto &p : t.presets) {
                    pl.push_back(color_index.count(p.color) ? color_index[p.color] : 0xFFFFFFFFu);
                    pl.push_back(f32_bits(p.value));
                    pl.push_back(p.rs);
                }
                ot.presets_count = (u32)t.presets.size();
                ot.presets_first = iw.push(pl);
                tints.push_back(ot);
            }
            // per-vertex tint mask samples of the face part
            auto fp = db.parts.find(xs.face_part);
            if (fp != db.parts.end()) {
                auto m = models.find(fp->second.model);
                if (m != models.end() && m->second.ok) {
                    const ModelOut &mo = m->second;
                    std::vector<u8> pl(sizeof(OskCgTintSamples));
                    OskCgTintSamples th{};
                    th.magic = OSK_CG_TINTS_MAGIC;
                    th.version = OSK_CG_VERSION;
                    th.tint_count = (u16)rs.tints.size();
                    th.face_part = xs.face_part;
                    th.vertex_count = mo.vertex_count;
                    std::memcpy(pl.data(), &th, sizeof th);
                    u32 missing = 0;
                    for (auto &t : rs.tints) {
                        Mask mk;
                        if (!mk.load(texbsa, t.mask)) missing++;
                        for (u32 v = 0; v < mo.vertex_count; v++) pl.push_back(mk.sample(mo.uv[v * 2], mo.uv[v * 2 + 1]));
                    }
                    pak.add(osk_cg_tint_key(r->form, (u32)s), OSK_ASSET_RECORDS, pl.data(), pl.size(),
                            fmt("cgtint:%s:%d", r->edid.c_str(), s));
                    rep += fmt("tints %s %s: %zu masks sampled at %u vertices (%u masks missing)\n", r->edid.c_str(),
                               s ? "F" : "M", rs.tints.size(), mo.vertex_count, missing);
                }
            }
        }
        orace.push_back(x);
    }
    // presets
    std::vector<OskCgPreset> opre;
    for (u32 pf : preset_forms) {
        const PresetData &p = db.presets[pf];
        OskCgPreset op{};
        op.form = pf;
        op.race = p.race;
        op.name = iw.str(p.edid);
        op.female = (p.acbs & 1) ? 1 : 0;
        op.weight = p.weight;
        op.height = p.height;
        op.hair_color = color_index.count(p.hclf) ? color_index[p.hclf] + 1 : 0;
        op.parts_count = (u32)p.parts.size();
        op.parts_first = iw.push(p.parts);
        std::memcpy(op.morph, p.nam9, sizeof op.morph);
        std::memcpy(op.face_parts, p.nama, sizeof op.face_parts);
        std::memcpy(op.skin_tone, p.qnam, sizeof op.skin_tone);
        std::vector<u32> tl;
        for (auto &t : p.tints) {
            tl.push_back(t.tini);
            tl.push_back(t.rgba);
            tl.push_back(f32_bits(t.value));
            tl.push_back(t.tias);
        }
        op.tints_count = (u32)p.tints.size();
        op.tints_first = iw.push(tl);
        op.face_set = p.ftst;
        opre.push_back(op);
    }
    // labels
    static const char *kSliderGmst[OSK_CG_S_COUNT] = {
        "sRSMSex", "sRSMWeight", "sRSMAge", "sRSMHeadPresets", "sRSMTone", "sRSMNoseTypes", "sRSMEyeTypes", "sRSMEyeColor",
        "sRSMBrowTypes", "sRSMMouthTypes", "sRSMHairPresets", "sRSMHairColorPresets", "sRSMFacialHairPresets",
        "sRSMFacialHairColorPresets", "sRSMScars", "sRSMPaint", "sRSMPaintColor", "sRSMComplexion", "sRSMComplexionColor",
        "sRSMDirt", "sRSMDirtColor", "sRSMNoseLength", "sRSMNoseHeight", "sRSMJawWidth", "sRSMJawHeight", "sRSMJawForward",
        "sRSMCheekboneHeight", "sRSMCheekboneWidth", "sRSMEyeWidth", "sRSMEyeHeight", "sRSMBrowHeight", "sRSMBrowWidth",
        "sRSMBrowForward", "sRSMMouthHeight", "sRSMMouthForward", "sRSMChinWidth", "sRSMChinLength", "sRSMChinForward",
        "sRSMEyeDepth", "sRSMLipColor", "sRSMCheekColor", "sRSMEyelinerColor", "sRSMEyeSocketUpperColor",
        "sRSMEyeSocketLowerColor", "sRSMLaughLines", "sRSMCheekColorLower", "sRSMNoseColor", "sRSMChinColor",
        "sRSMNeckColor", "sRSMForeheadColor"};
    static const char *kCatGmst[OSK_CG_CAT_COUNT] = {"sRSMRace", "sRSMBody", "sRSMHead", "sRSMFace", "sRSMEyes", "sRSMBrow", "sRSMMouth"};
    std::vector<u32> labels(OSK_CG_LABEL_COUNT, 0);
    for (int i = 0; i < OSK_CG_S_COUNT; i++) labels[OSK_CG_LABEL_SLIDER + i] = iw.str(db.gmst[kSliderGmst[i]]);
    for (int i = 0; i < OSK_CG_CAT_COUNT; i++) labels[OSK_CG_LABEL_CAT + i] = iw.str(db.gmst[kCatGmst[i]]);
    auto tr = [&](const char *k) { return db.translate.count(k) ? db.translate[k] : std::string(k + 1); };
    labels[OSK_CG_LABEL_NAME] = iw.str(tr("$NAME"));
    labels[OSK_CG_LABEL_RACE_CAPS] = iw.str(tr("$RACE"));
    labels[OSK_CG_LABEL_DONE] = iw.str(tr("$Done"));
    labels[OSK_CG_LABEL_BACK] = iw.str(tr("$Back"));
    labels[OSK_CG_LABEL_MALE] = iw.str(db.gmst["sMale"]);
    labels[OSK_CG_LABEL_FEMALE] = iw.str(db.gmst["sFemale"]);
    labels[OSK_CG_LABEL_CONFIRM_PRESET] = iw.str(db.gmst["sRSMConfirmDestruction"]);
    labels[OSK_CG_LABEL_NAME_WARNING] = iw.str(db.gmst["sRSMNameWarning"]);
    labels[OSK_CG_LABEL_FINISHED] = iw.str(db.gmst["sRSMConfirm"]);
    labels[OSK_CG_LABEL_YES] = iw.str(db.gmst["sYes"]);
    labels[OSK_CG_LABEL_NO] = iw.str(db.gmst["sNo"]);
    std::sort(parts.begin(), parts.end(), [](const OskCgPart &a, const OskCgPart &b) { return a.form < b.form; });
    std::vector<u8> ix(sizeof(OskCgIndex));
    auto app = [&](const void *p, size_t n) {
        while (ix.size() % 8) ix.push_back(0);
        u32 off = (u32)ix.size();
        ix.insert(ix.end(), (const u8 *)p, (const u8 *)p + n);
        return off;
    };
    OskCgIndex h{};
    h.magic = OSK_CG_MAGIC;
    h.version = OSK_CG_VERSION;
    h.race_count = (u16)orace.size();
    h.part_count = (u16)parts.size();
    h.preset_count = (u16)opre.size();
    h.color_count = (u16)colors.size();
    h.label_count = OSK_CG_LABEL_COUNT;
    h.races_off = app(orace.data(), orace.size() * sizeof(OskCgRace));
    h.parts_off = app(parts.data(), parts.size() * sizeof(OskCgPart));
    h.presets_off = app(opre.data(), opre.size() * sizeof(OskCgPreset));
    h.colors_off = app(colors.data(), colors.size() * sizeof(OskCgColor));
    h.tints_off = app(tints.data(), tints.size() * sizeof(OskCgTint));
    h.tint_count = (u32)tints.size();
    h.list_off = app(iw.list.data(), iw.list.size() * 4);
    h.list_count = (u32)iw.list.size();
    h.labels_off = app(labels.data(), labels.size() * 4);
    h.strings_off = app(iw.strings.data(), iw.strings.size());
    h.strings_size = (u32)iw.strings.size();
    std::memcpy(ix.data(), &h, sizeof h);
    pak.add(osk_cg_index_key(), OSK_ASSET_RECORDS, ix.data(), ix.size(), "cg:index");
    pak.finish();
    out.races = orace.size();
    out.parts = parts.size();
    out.presets = opre.size();
    out.textures.assign(textures.begin(), textures.end());
    std::string head = fmt("osk-chargen -> %s: %zu races, %zu head parts, %zu presets, %zu colours, %zu tint layers, "
                           "%zu meshes (%zu failed), %zu morph payloads, index %zu bytes, %zu textures referenced\n",
                           o.out_pak.c_str(), out.races, out.parts, out.presets, colors.size(), tints.size(), out.meshes,
                           out.failed, out.morph_payloads, ix.size(), out.textures.size());
    write_text(o.report, head + rep);
    std::printf("%s", head.c_str());
    return true;
}

}  // namespace oska
