// osk-particles: NIF particle systems of every placed base object -> particles.osk (osk/particles.h, T-PARTICLES).
//
//   osk-particles --data <Skyrim/Data> [--out particles.osk] [--plugins Skyrim.esm,Update.esm] [--mesh path.nif]...
//                 [--only-meshes list.txt] [--keep-event-fx] [--menu list.txt]
//
// Opens the install READ-ONLY. For every winning base record with a world model (osk::cell::type_has_world_model), the
// model NIF is parsed with particle systems (NifParseOptions::particles); BSValueNode add-on nodes pull in the ADDN
// record whose DATA matches the node's Value. --only-meshes restricts the scan to a mesh list (e.g. meshes_needed.txt
// of the converted region, so the texture list stays small); --mesh adds a mesh without a base (magic FX, tests).
// Event FX (furniture in use, traps, collapses, animated doors, spells; kEventFx) are left out unless --keep-event-fx.
// Writes next to --out: particles_report.txt, particles_dump.txt, particles_textures_needed.txt (for osk-tex --list).
#include "plugin_list.h"
#include "behavior_rest.h"
#include "bsa.h"
#include "cell_build.h"
#include "esm_reader.h"
#include "nif.h"
#include "particles_build.h"
#include "util.h"

#include "common/pak_writer.h"

#include <osk/hash.h>
#include <osk/particles.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

using namespace osk;
using namespace oska;
using esm::tag;

namespace {

u32 rd_u32(const u8 *p) { u32 v; std::memcpy(&v, p, 4); return v; }

std::string dir_of(const std::string &p) {
    size_t s = p.find_last_of('/');
    return s == std::string::npos ? std::string(".") : p.substr(0, s);
}

struct SetOut {
    std::string mesh;
    std::vector<PsysEmitterOut> emitters;
    std::vector<std::string> sources;  // per emitter: "<nif>:<system name>"
    bool addon = false;
};

const f32 kIdentity[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};

}  // namespace

int main(int argc, char **argv) {
    std::string data_dir, out = "particles.osk", plugins = "Skyrim.esm,Update.esm", only_list;
    bool keep_event_fx = false;
    std::string menu_list; // only these models, for the menus (menu_particles.osk)
    std::vector<std::string> extra_meshes;
    std::string magic_out; // --magic-art LIST: every magic effect's art models (issue #4), written to LIST for osk-mesh
    std::string fx_list;   // --fx-states LIST: osk-fxstates --models
    std::set<std::string> magic_art; // ... the ones that came from it (many are meshes only: no warning)
    for (int i = 1; i < argc; i++) {
        const std::string a = argv[i];
        if (a == "--data" && i + 1 < argc) data_dir = argv[++i];
        else if (a == "--out" && i + 1 < argc) out = argv[++i];
        else if (a == "--plugins" && i + 1 < argc) plugins = argv[++i];
        else if (a == "--mesh" && i + 1 < argc) extra_meshes.push_back(argv[++i]);
        else if (a == "--only-meshes" && i + 1 < argc) only_list = argv[++i];
        else if (a == "--menu" && i + 1 < argc) menu_list = argv[++i];
        else if (a == "--keep-event-fx") keep_event_fx = true;
        else if (a == "--magic-art" && i + 1 < argc) magic_out = argv[++i];
        else if (a == "--fx-states" && i + 1 < argc) fx_list = argv[++i];
        else {
            std::fprintf(stderr,
                         "usage: osk-particles --data <Skyrim Data dir> [--out particles.osk] [--plugins a,b] [--mesh m.nif]...\n"
                         "                     [--only-meshes list.txt] [--keep-event-fx] [--menu list.txt]\n"
                         "                     [--magic-art models_out.txt] [--fx-states states.txt]\n");
            return a == "-h" || a == "--help" ? 0 : 2;
        }
    }
    if (data_dir.empty()) {
        std::fprintf(stderr, "usage: osk-particles --data <Skyrim Data dir> [--out particles.osk]\n");
        return 2;
    }
    std::set<std::string> only;
    if (!only_list.empty()) {
        FILE *f = std::fopen(only_list.c_str(), "rb");
        if (!f) { std::fprintf(stderr, "error: cannot read %s\n", only_list.c_str()); return 1; }
        char line[1024];
        while (std::fgets(line, sizeof line, f)) {
            std::string s = line;
            while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
            if (!s.empty()) only.insert(norm_path(s));
        }
        std::fclose(f);
    }
    if (!menu_list.empty()) {
        FILE *f = std::fopen(menu_list.c_str(), "rb");
        if (!f) { std::fprintf(stderr, "error: cannot read %s\n", menu_list.c_str()); return 1; }
        char line[1024];
        while (std::fgets(line, sizeof line, f)) {
            line[std::strcspn(line, "\r\n ")] = 0;
            if (line[0]) extra_meshes.push_back(line);
        }
        std::fclose(f);
    }
    esm::LoadOrder lo;
    std::string err;
    plugins = osk::esm::resolve_plugins_or_die(data_dir, plugins);  // auto / @plugins.txt / masters first
    for (size_t p = 0; p <= plugins.size();) {
        size_t c = plugins.find(',', p);
        if (c == std::string::npos) c = plugins.size();
        const std::string name = plugins.substr(p, c - p);
        p = c + 1;
        if (!name.empty() && !lo.add_file(data_dir + "/" + name, &err)) {
            std::fprintf(stderr, "error: %s\n", err.c_str());
            return 1;
        }
    }
    if (!lo.build(&err)) {
        std::fprintf(stderr, "error: %s\n", err.c_str());
        return 1;
    }
    BsaSet bsa;
    if (!bsa.open_data_dir(data_dir, {"Meshes"}, &err)) {
        std::fprintf(stderr, "error: %s\n", err.c_str());
        return 1;
    }

    // ADDN: DATA (node index) -> model
    std::map<u32, std::string> addn_model;
    std::map<u32, std::string> addn_edid;
    for (const auto &r : lo.records()) {
        if (r.type != tag("ADDN") || lo.winner(r.form_id) != &r || r.deleted()) continue;
        esm::RecordData d;
        if (!lo.read(r, d)) continue;
        const esm::Subrecord *s = d.find(tag("DATA"));
        std::string m = d.zstring(tag("MODL"));
        if (!s || s->size < 4 || m.empty()) continue;
        u32 idx = rd_u32(s->data);
        addn_model[idx] = esm::normalize_asset_path(m, "meshes/");
        addn_edid[idx] = d.zstring(tag("EDID"));
    }

    // parse cache: model -> parsed NIF (particles + value nodes), or failure
    struct Parsed {
        bool ok = false;
        std::string err;
        NifFile nif;
    };
    BsaSet graphs; // the behaviour graphs: which of a model's animations is its rest (behavior_rest.h)
    if (!graphs.open_data_dir(data_dir, {"Animations"}, &err)) std::fprintf(stderr, "warning: %s (resting effects are guessed)\n", err.c_str());
    BehaviorRest rest([&](const std::string &p, std::vector<u8> &b) { std::string e; return graphs.find(p) && graphs.extract(p, b, &e); });
    bool played = false; // models the game starts itself (--mesh, --magic): they play, they don't rest
    std::map<std::string, Parsed> cache;
    auto parse = [&](const std::string &model) -> const Parsed & {
        auto it = cache.find(model);
        if (it != cache.end()) return it->second;
        Parsed &p = cache[model];
        std::vector<u8> bytes;
        if (!bsa.extract(model, bytes, &p.err)) return p;
        NifParseOptions po;
        po.particles = true;
        if (!played) po.sequences = rest.of(model, bytes);
        p.ok = nif_parse(bytes.data(), bytes.size(), po, p.nif, p.err);
        if (std::getenv("OSK_PSYS_DEBUG")) {
            std::fprintf(stderr, "[dbg] %s ok=%d psys=%zu value_nodes=%zu err=%s\n", model.c_str(), (int)p.ok, p.nif.psys.size(),
                         p.nif.value_nodes.size(), p.err.c_str());
            for (auto &kv : p.nif.stats.unhandled) std::fprintf(stderr, "[dbg]   unhandled %s %u\n", kv.first.c_str(), kv.second);
        }
        if (p.ok) {  // only keep what we need
            p.nif.geoms.clear();
            p.nif.blocks = NifBlockTable();
        }
        return p;
    };

    PsysBuildStats st;
    std::map<std::string, u32> parse_fail;
    std::map<std::string, SetOut> sets;      // by mesh path
    std::map<std::string, bool> mesh_has;    // mesh path -> has a set
    std::map<u32, u32> addon_uses, addon_missing;
    std::vector<std::string> notes;
    // Event FX: NIFs whose particles play on a gameplay / animation trigger (furniture in use, traps, collapses, doors,
    // spells, dragon deaths). Looping them as ambient emitters would be wrong, and the runtime has no triggers yet, so
    // they are left out (listed in the report). [INF] path list from the dump of the whole game; --keep-event-fx keeps
    // them.
    static const char *const kEventFx[] = {"/dragonfurniture/", "/animated/", "/traps/", "animating", "fxpoisongaswithonoff",
                                           "milllogpile", "meshes/magic/", "impact", "dragondeath", "fxalduinexplosion",
                                           "cwfxcatapult", "fxcobwebexplosion", "fxdragonscales", "greybeardwords/",
                                           "powerword"};
    std::map<std::string, u32> event_skips;
    auto is_event_fx = [&](const std::string &path) -> bool {
        if (keep_event_fx) return false;
        for (const char *k : kEventFx)
            if (path.find(k) != std::string::npos) return true;
        return false;
    };
    auto build_set = [&](const std::string &model) -> bool {
        auto it = mesh_has.find(model);
        if (it != mesh_has.end()) return it->second;

        const Parsed &p = parse(model);
        if (!p.ok) {
            parse_fail[p.err]++;
            return mesh_has[model] = false;
        }
        SetOut so;
        so.mesh = model;
        auto add_systems = [&](const NifFile &nif, const std::string &src, const f32 place[12], bool addon) {
            for (const NifParticleSystem &ps : nif.psys) {
                PsysEmitterOut eo;
                std::string why;
                if (!psys_convert(ps, place, addon, eo, why, st)) {
                    notes.push_back(src + ":" + ps.name + ": skipped (" + why + ")");
                    continue;
                }
                for (auto &n : eo.notes) notes.push_back(src + ":" + ps.name + ": " + n);
                so.emitters.push_back(std::move(eo));
                so.sources.push_back(src + ":" + ps.name);
                so.addon |= addon;
            }
        };
        add_systems(p.nif, model, kIdentity, false);
        for (const NifValueNode &vn : p.nif.value_nodes) {
            auto am = addn_model.find(vn.value);
            if (am == addn_model.end()) {
                addon_missing[vn.value]++;
                continue;
            }
            addon_uses[vn.value]++;
            const Parsed &ap = parse(am->second);
            if (!ap.ok) {
                parse_fail[ap.err]++;
                continue;
            }
            if (!ap.nif.psys.empty() && is_event_fx(am->second)) {
                event_skips[am->second]++;
                continue;
            }
            add_systems(ap.nif, am->second + "@" + vn.name, vn.world, true);
        }
        bool has = !so.emitters.empty();
        if (has && is_event_fx(model)) {
            event_skips[model]++;
            has = false;
        }
        if (has) sets[model] = std::move(so);
        return mesh_has[model] = has;
    };

    std::map<u32, std::string> base_model;   // base form id -> model with a set
    std::map<std::string, u32> base_types;
    u32 bases_scanned = 0;
    for (const auto &r : lo.records()) {
        if (!cell::type_has_world_model(r.type) || lo.winner(r.form_id) != &r || r.deleted()) continue;
        esm::RecordData d;
        if (!lo.read(r, d)) continue;
        std::string m = d.zstring(r.type == tag("ARMO") ? tag("MOD2") : tag("MODL"));
        if (m.empty() || !menu_list.empty()) continue;
        m = esm::normalize_asset_path(m, "meshes/");
        if (!only.empty() && !only.count(m)) continue;
        bases_scanned++;
        if (build_set(m)) {
            base_model[r.form_id] = m;
            base_types[esm::tag_str(r.type)]++;
        }
    }
    if (!magic_out.empty()) { // the models the game shows for magic effects: MGEF casting / hit art (ARTO), projectile
        // (PROJ), explosion (EXPL), and the impact set's (IPDS -> IPCT) model most materials get; the app draws them
        // where spells are cast, fly and land (engine/app/app_magic.c, app/fx_art.h)
        std::map<u32, std::string> model_of; // ARTO / PROJ / EXPL / IPCT -> model
        std::map<u32, std::vector<u32>> ipds; // IPDS -> IPCT per material
        for (const auto &r : lo.records()) {
            const bool art = r.type == tag("ARTO") || r.type == tag("PROJ") || r.type == tag("EXPL") || r.type == tag("IPCT");
            if ((!art && r.type != tag("IPDS")) || lo.winner(r.form_id) != &r || r.deleted()) continue;
            esm::RecordData d;
            if (!lo.read(r, d)) continue;
            if (art) {
                std::string m = d.zstring(tag("MODL"));
                if (!m.empty()) model_of[r.form_id] = esm::normalize_asset_path(m, "meshes/");
                continue;
            }
            for (const auto &x : d.subs())
                if (x.type == tag("PNAM") && x.size >= 8) ipds[r.form_id].push_back(lo.resolve(r.plugin, rd_u32(x.data + 4)));
        }
        std::set<std::string> art;
        auto add = [&](u32 form) {
            auto it = model_of.find(form);
            if (it != model_of.end()) art.insert(it->second);
        };
        for (const auto &r : lo.records()) {
            if (r.type != tag("MGEF") || lo.winner(r.form_id) != &r || r.deleted()) continue;
            esm::RecordData d;
            if (!lo.read(r, d)) continue;
            const esm::Subrecord *x = d.find(tag("DATA"));
            if (!x || x->size < 120) continue;
            auto ref = [&](u32 off) { const u32 v = rd_u32(x->data + off); return v ? lo.resolve(r.plugin, v) : 0u; };
            add(ref(72)), add(ref(76)), add(ref(92)), add(ref(96)), add(ref(116)); // projectile, explosion, casting / hit / enchant art
            auto ip = ipds.find(ref(100));
            if (ip != ipds.end()) { // the model most materials get (osk-records OskRecIpds)
                std::map<std::string, int> n;
                for (u32 c : ip->second)
                    if (model_of.count(c)) n[model_of[c]]++;
                const std::string *best = nullptr;
                int most = 0;
                for (const auto &kv : n)
                    if (kv.second > most) best = &kv.first, most = kv.second;
                if (best) art.insert(*best);
            }
        }
        FILE *f = std::fopen(magic_out.c_str(), "wb");
        if (!f) { std::fprintf(stderr, "error: cannot write %s\n", magic_out.c_str()); return 1; }
        for (const std::string &m : art) {
            std::fprintf(f, "%s\n", m.c_str());
            extra_meshes.push_back(m);
        }
        magic_art = art;
        std::fclose(f);
        std::printf("osk-particles: %zu magic effect models -> %s\n", art.size(), magic_out.c_str());
    }
    keep_event_fx = true; // --mesh is explicit (magic FX, tests): never filtered
    played = true;
    for (std::string m : extra_meshes) {
        m = norm_path(m);
        if (m.compare(0, 7, "meshes/") != 0) m = "meshes/" + m;
        cache.erase(m);
        mesh_has.erase(m); // a world model met above was judged with the event filter on: judge it again
        if (!build_set(m) && menu_list.empty() && !magic_art.count(m)) std::fprintf(stderr, "warning: --mesh %s has no convertible particle system\n", m.c_str());
    }

    if (!fx_list.empty()) { // what the states of a behaviour graph add (osk/fx_states.h): under the keys osk-fxstates gave them
        FILE *f = std::fopen(fx_list.c_str(), "rb");
        if (!f) { std::fprintf(stderr, "error: cannot read %s\n", fx_list.c_str()); return 1; }
        char line[4096];
        size_t n = 0;
        while (std::fgets(line, sizeof line, f)) {
            line[std::strcspn(line, "\r\n")] = 0;
            std::vector<std::string> c(1);
            for (const char *p = line; *p; p++)
                if (*p == '\t') c.emplace_back();
                else c.back() += *p;
            std::vector<u8> bytes;
            if (c.size() != 4 || !bsa.extract(c[1], bytes, &err)) continue;
            auto systems = [&](const std::string &names) {
                NifParseOptions po;
                po.particles = true;
                po.sequences.emplace_back();
                for (char ch : names)
                    if (ch == '|') po.sequences.emplace_back();
                    else po.sequences.back() += ch;
                NifFile nif;
                std::string why;
                SetOut r;
                if (!nif_parse(bytes.data(), bytes.size(), po, nif, why)) return r;
                for (const NifParticleSystem &ps : nif.psys) {
                    PsysEmitterOut eo;
                    if (!psys_convert(ps, kIdentity, false, eo, why, st)) continue;
                    r.emitters.push_back(std::move(eo));
                    r.sources.push_back(c[1] + ":" + ps.name);
                }
                return r;
            };
            SetOut now = systems(c[2]), so;
            const SetOut before = c[3] == "-" ? SetOut() : systems(c[3]);
            so.mesh = c[0];
            for (size_t i = 0; i < now.emitters.size(); i++) {
                bool same = false;
                for (const PsysEmitterOut &b : before.emitters) same |= psys_same(now.emitters[i], b);
                if (same) continue;
                so.emitters.push_back(std::move(now.emitters[i]));
                so.sources.push_back(now.sources[i]);
            }
            if (so.emitters.empty()) continue;
            sets[c[0]] = std::move(so);
            n++;
        }
        std::fclose(f);
        std::printf("osk-particles: %zu effect states\n", n);
    }

    // ---- write ----
    std::vector<std::pair<u64, const SetOut *>> order;
    for (auto &kv : sets) order.push_back({osk_path_key(kv.first.c_str()), &kv.second});
    std::sort(order.begin(), order.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
    for (size_t i = 1; i < order.size(); i++)
        if (order[i].first == order[i - 1].first) {
            std::fprintf(stderr, "error: mesh key collision %s / %s\n", order[i].second->mesh.c_str(), order[i - 1].second->mesh.c_str());
            return 1;
        }
    std::vector<OskPsysSet> out_sets;
    std::vector<OskPsysEmitter> out_em;
    std::vector<OskMaterial> mats;
    std::vector<f32> points;
    std::vector<std::array<u16, 4>> uvs;
    std::set<std::string> textures;
    std::map<std::string, u32> set_index_of;
    std::string dump;
    for (auto &o : order) {
        const SetOut &so = *o.second;
        OskPsysSet s{};
        s.mesh_key = o.first;
        s.emitter_first = (u32)out_em.size();
        s.emitter_count = (u16)std::min<size_t>(so.emitters.size(), 0xFFFF);
        s.flags = so.addon ? 1 : 0;
        f32 mn[3] = {1e30f, 1e30f, 1e30f}, mx[3] = {-1e30f, -1e30f, -1e30f};
        cell::appendf(dump, "set %zu %016llx %s (%u emitters)\n", out_sets.size(), (unsigned long long)o.first, so.mesh.c_str(),
                      (unsigned)s.emitter_count);
        for (size_t i = 0; i < s.emitter_count; i++) {
            const PsysEmitterOut &eo = so.emitters[i];
            OskPsysEmitter e = eo.e;
            u32 mi = 0;
            for (; mi < mats.size(); mi++)
                if (!std::memcmp(&mats[mi], &eo.mat, sizeof eo.mat)) break;
            if (mi == mats.size()) mats.push_back(eo.mat);
            e.material = (u16)mi;
            e.point_first = (u32)(points.size() / 4);
            points.insert(points.end(), eo.points.begin(), eo.points.end());
            e.uv_first = (u32)uvs.size();
            uvs.insert(uvs.end(), eo.uvs.begin(), eo.uvs.end());
            for (auto &t : eo.textures) textures.insert(t);
            for (int k = 0; k < 3; k++) {
                mn[k] = std::min(mn[k], e.sphere[k] - e.sphere[3]);
                mx[k] = std::max(mx[k], e.sphere[k] + e.sphere[3]);
            }
            cell::appendf(dump, "  [%zu] %s mat %u\n      %s\n", i, so.sources[i].c_str(), mi, psys_describe(e, eo.mat).c_str());
            out_em.push_back(e);
        }
        for (int k = 0; k < 3; k++) s.sphere[k] = 0.5f * (mn[k] + mx[k]);
        f32 d[3] = {mx[0] - mn[0], mx[1] - mn[1], mx[2] - mn[2]};
        s.sphere[3] = 0.5f * std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        set_index_of[so.mesh] = (u32)out_sets.size();
        out_sets.push_back(s);
    }
    std::vector<OskPsysBase> out_bases;
    for (auto &kv : base_model) out_bases.push_back({kv.first, set_index_of[kv.second]});  // std::map: sorted

    auto align16 = [](std::vector<u8> &v) { while (v.size() & 15u) v.push_back(0); };
    std::vector<u8> payload(sizeof(OskPsysHeader));
    OskPsysHeader h{};
    h.magic = OSK_PSYS_MAGIC;
    h.version = OSK_PSYS_VERSION;
    auto put = [&](const void *src, size_t bytes, u32 &off) {
        align16(payload);
        off = (u32)payload.size();
        const u8 *b = (const u8 *)src;
        payload.insert(payload.end(), b, b + bytes);
    };
    h.set_count = (u32)out_sets.size();
    put(out_sets.data(), out_sets.size() * sizeof(OskPsysSet), h.set_offset);
    h.base_count = (u32)out_bases.size();
    put(out_bases.data(), out_bases.size() * sizeof(OskPsysBase), h.base_offset);
    h.emitter_count = (u32)out_em.size();
    put(out_em.data(), out_em.size() * sizeof(OskPsysEmitter), h.emitter_offset);
    h.material_count = (u32)mats.size();
    put(mats.data(), mats.size() * sizeof(OskMaterial), h.material_offset);
    h.point_count = (u32)(points.size() / 4);
    put(points.data(), points.size() * sizeof(f32), h.point_offset);
    h.uv_count = (u32)uvs.size();
    put(uvs.data(), uvs.size() * 8, h.uv_offset);
    align16(payload);
    std::memcpy(payload.data(), &h, sizeof h);
    std::string v = validate_osps(payload.data(), payload.size());
    if (!v.empty()) {
        std::fprintf(stderr, "error: invalid OSPS payload: %s\n", v.c_str());
        return 1;
    }
    PakWriter pw;
    const char *const key = menu_list.empty() ? OSK_PSYS_KEY_PATH : OSK_PSYS_MENU_KEY_PATH;
    if (!pw.open(out) || !pw.add(osk_path_key(key), OSK_ASSET_RAW, payload.data(), payload.size(), key) ||
        !pw.finish()) {
        std::fprintf(stderr, "error: cannot write %s\n", out.c_str());
        return 1;
    }
    const std::string dir = dir_of(out);
    std::string tl;
    for (auto &t : textures) tl += t + "\n";
    write_text(dir + "/particles_textures_needed.txt", tl);
    write_text(dir + "/particles_dump.txt", dump);
    std::string rep;
    cell::appendf(rep, "osk-particles (T-PARTICLES) %s\n", out.c_str());
    cell::appendf(rep, "bases scanned %u (with a model%s), bases with particles %zu, sets %zu, emitters %zu, materials %zu, "
                       "mesh points %u, sub-texture rects %zu, textures %zu, payload %zu B\n",
                  bases_scanned, only.empty() ? "" : ", restricted by --only-meshes", out_bases.size(), out_sets.size(),
                  out_em.size(), mats.size(), h.point_count, uvs.size(), textures.size(), payload.size());
    cell::appendf(rep, "particle systems %u, converted %u, add-on emitters %u, birth keyed %u (burst %u), visibility keyed %u, "
                       "flipbook %u\n",
                  st.systems, st.converted, st.addon, st.birth_keyed, st.burst, st.vis_keyed, st.subtex);
    rep += "bases by type:\n";
    for (auto &kv : base_types) cell::appendf(rep, "  %-6s %u\n", kv.first.c_str(), kv.second);
    rep += "emitter types:\n";
    for (auto &kv : st.emitters) cell::appendf(rep, "  %-36s %u\n", kv.first.c_str(), kv.second);
    rep += "modifiers on converted systems:\n";
    for (auto &kv : st.modifiers) cell::appendf(rep, "  %-36s %u\n", kv.first.c_str(), kv.second);
    rep += "skipped systems:\n";
    for (auto &kv : st.skipped) cell::appendf(rep, "  %-60s %u\n", kv.first.c_str(), kv.second);
    cell::appendf(rep, "event FX left out (need a gameplay / animation trigger; --keep-event-fx keeps them): %zu NIFs with particles\n",
                  event_skips.size());
    for (auto &kv : event_skips) cell::appendf(rep, "  %s\n", kv.first.c_str());
    rep += "not converted (modifiers / controllers):\n";
    for (auto &kv : st.unhandled) cell::appendf(rep, "  %-60s %u\n", kv.first.c_str(), kv.second);
    cell::appendf(rep, "add-on nodes: %zu ADDN records, %zu indices used, %zu value-node indices without an ADDN\n",
                  addn_model.size(), addon_uses.size(), addon_missing.size());
    for (auto &kv : addon_uses)
        cell::appendf(rep, "  ADDN %u %-40s %s (%u nodes)\n", kv.first, addn_edid[kv.first].c_str(), addn_model[kv.first].c_str(), kv.second);
    for (auto &kv : addon_missing) cell::appendf(rep, "  value %u: no ADDN (%u nodes)\n", kv.first, kv.second);
    rep += "parse failures:\n";
    for (auto &kv : parse_fail) cell::appendf(rep, "  %-60s %u\n", kv.first.c_str(), kv.second);
    rep += "notes:\n";
    for (auto &n : notes) rep += "  " + n + "\n";
    write_text(dir + "/particles_report.txt", rep);
    std::printf("osk-particles: %zu bases, %zu sets, %zu emitters, %zu materials, %zu textures, %zu B -> %s\n", out_bases.size(),
                out_sets.size(), out_em.size(), mats.size(), textures.size(), payload.size(), out.c_str());
    return 0;
}
