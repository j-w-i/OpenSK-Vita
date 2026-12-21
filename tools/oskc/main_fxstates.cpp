// osk-fxstates: what placed models with a behaviour graph look like while something happens to them (forge flames, magic
// barriers, standing stones) -> fxstates.osk (osk/fx_states.h).
//
//   osk-fxstates --data <Skyrim/Data> --out fxstates.osk [--variants mesh_variants.txt] [--models models.txt]
//                [--tex-list textures.txt] [--threads n] [-v]
//
// Reads the install only. --models: a line "key path<TAB>model<TAB>sequences<TAB>resting sequences or -" (each list split
// by "|") for each state with particles of its own, for osk-particles --fx-states; "-": all of the state's are wanted.
#include "behavior_rest.h"
#include "bsa.h"
#include "mesh.h"
#include "mesh_variants.h"
#include "nif_seq.h"
#include "particles_build.h"
#include "texture_driver.h"
#include "util.h"

#include "common/pak_writer.h"

#include <osk/fx_states.h>

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>

using namespace oska;

namespace {

u64 key_of(const std::string &s) { return osk_path_key(s.c_str()); }
std::string lower(std::string s) {
    for (char &c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}
std::string joined(const std::vector<std::string> &v) {
    std::string r;
    for (const std::string &s : v) r += (r.empty() ? "" : "|") + s;
    return r;
}

struct State {
    std::string path, sequences;
    bool particles = false, instead = false; // has its own; they stand in for the resting ones
    std::vector<u8> payload;
};
struct Item {
    std::string model;
    std::vector<u8> graph;
    std::vector<State> states;
    std::vector<std::string> rest;
    std::set<std::string> textures;
    std::string log;
};

template <class T> void put(std::vector<u8> &o, const T &v) { o.insert(o.end(), (const u8 *)&v, (const u8 *)&v + sizeof v); }

std::vector<PsysEmitterOut> systems(const std::vector<u8> &d, const std::vector<std::string> &sequences) {
    static const f32 none[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    NifParseOptions po;
    po.particles = true;
    po.sequences = sequences;
    NifFile nif;
    std::string err, why;
    std::vector<PsysEmitterOut> r;
    PsysBuildStats st;
    if (!nif_parse(d.data(), d.size(), po, nif, err)) return r;
    for (const NifParticleSystem &ps : nif.psys) {
        PsysEmitterOut e;
        if (psys_convert(ps, none, false, e, why, st)) r.push_back(std::move(e));
    }
    return r;
}
// Whether each of `a` is in `b`. Systems of a state that plays once don't count at rest: they never start there.
bool all_in(const std::vector<PsysEmitterOut> &a, const std::vector<PsysEmitterOut> &b, bool no_bursts) {
    for (const PsysEmitterOut &x : a) {
        bool in = no_bursts && (x.e.flags & OSK_PSYS_F_BURST);
        for (const PsysEmitterOut &y : b) in |= psys_same(x, y);
        if (!in) return false;
    }
    return true;
}

void convert(Item &it, const std::vector<u8> &d, const std::vector<BehaviorMachine> &machines) {
    NifFile nif;
    std::string err, why;
    if (!nif_parse(d.data(), d.size(), nif, err)) return;
    const seq::File file{d, nif};
    std::map<std::string, seq::Sequence> have;
    for (size_t b = 0; b < nif.blocks.type_of.size(); b++)
        if (file.is_sequence(b)) {
            seq::Sequence q;
            file.read_sequence(b, q, why);
            have.emplace(lower(file.sequence_name(b)), std::move(q));
        }
    std::vector<std::vector<std::string>> rests; // of each machine: its resting sequence or none
    for (const BehaviorMachine &m : machines) {
        const u32 r = m.rest();
        std::vector<std::string> s;
        if (r < m.states.size() && have.count(lower(m.states[r].sequence))) s.push_back(m.states[r].sequence);
        it.rest.insert(it.rest.end(), s.begin(), s.end());
        rests.push_back(std::move(s));
    }
    if (it.rest.empty()) return;
    const std::vector<PsysEmitterOut> rest_ps = systems(d, it.rest);
    std::vector<OskFxMachine> om;
    std::vector<OskFxState> os;
    std::vector<OskFxLink> ol;
    std::map<std::string, OskFxState> done; // sequence -> model, flags, seconds
    auto links = [&](const std::vector<std::pair<std::string, u32>> &v, u32 first, u16 &at, u16 &n) {
        at = (u16)ol.size();
        for (const auto &t : v) {
            if (t.first == "end") continue;
            OskFxLink l{};
            l.event = key_of(t.first), l.to = (u16)(first + t.second);
            ol.push_back(l);
        }
        n = (u16)(ol.size() - at);
    };
    for (size_t mi = 0; mi < machines.size() && mi < OSK_FXG_MACHINES; mi++) {
        const BehaviorMachine &m = machines[mi];
        OskFxMachine o{};
        o.state_first = (u16)os.size(), o.state_count = (u16)m.states.size(), o.rest = (u16)(o.state_first + m.rest());
        for (const BehaviorState &b : m.states) {
            OskFxState s{};
            const std::string name = lower(b.sequence);
            const auto q = have.find(name);
            if (q != have.end() && !done.count(name)) {
                OskFxState &x = done[name];
                x = OskFxState{};
                x.name = key_of(name);
                x.seconds = (q->second.stop - q->second.start) / (q->second.frequency > 1e-3f ? q->second.frequency : 1.f);
                if (q->second.cycle != 2) x.flags |= OSK_FXST_LOOP;
                MeshOptions opt;
                opt.lod_levels = 0;
                opt.sequences.push_back(b.sequence); // the others stay as they rest
                for (size_t k = 0; k < rests.size(); k++)
                    if (k != mi) opt.sequences.insert(opt.sequences.end(), rests[k].begin(), rests[k].end());
                opt.state_of = it.rest;
                MeshResult r;
                std::string e;
                State st;
                st.path = it.model + "#" + name, st.sequences = joined(opt.sequences);
                if (!it.rest.empty() && lower(rests[mi].empty() ? std::string() : rests[mi][0]) != name) {
                    const std::vector<PsysEmitterOut> ps = systems(d, opt.sequences);
                    st.instead = !all_in(rest_ps, ps, true);
                    st.particles = !ps.empty() && !(all_in(ps, rest_ps, false) && !st.instead);
                    if (st.instead) x.flags |= OSK_FXST_PARTICLES;
                    if (convert_nif(d.data(), d.size(), it.model, opt, r, e)) {
                        if (r.state_whole) x.flags |= OSK_FXST_WHOLE;
                        it.textures.insert(r.textures.begin(), r.textures.end());
                        it.log += fmt("    %-24s %.2f s%s%s %zu bytes\n", b.sequence.c_str(), (double)x.seconds, x.flags & OSK_FXST_LOOP ? " loop" : "",
                                      r.state_whole ? " whole" : "", r.payload.size());
                        st.payload = std::move(r.payload);
                    } else {
                        it.log += fmt("    %-24s %.2f s: %s\n", b.sequence.c_str(), (double)x.seconds, e.c_str());
                    }
                    if (st.particles || st.instead) it.log += fmt("        particles%s%s\n", st.particles ? "" : ": none", st.instead ? " instead of the resting ones" : "");
                    if (!st.payload.empty() || st.particles || st.instead) x.model = key_of(st.path);
                    it.states.push_back(std::move(st)); // (its particles may differ still)
                }
            }
            if (q != have.end()) s = done[name];
            s.end = 0xFFFF;
            for (const auto &t : b.on)
                if (t.first == "end" && s.end == 0xFFFF) s.end = (u16)(o.state_first + t.second);
            links(b.on, o.state_first, s.link_first, s.link_count);
            os.push_back(s);
        }
        links(m.any, o.state_first, o.link_first, o.link_count);
        om.push_back(o);
    }
    bool looks = false;
    for (const OskFxState &s : os) looks |= s.model != 0;
    if (ol.empty() || !looks) { it.states.clear(); return; } // nothing ever happens to it, or nothing one sees
    OskFxGraph g{};
    g.magic = OSK_FXG_MAGIC, g.version = OSK_FXG_VERSION;
    g.machine_count = (u16)om.size(), g.state_count = (u16)os.size(), g.link_count = (u16)ol.size();
    put(it.graph, g);
    for (const auto &x : om) put(it.graph, x);
    while (it.graph.size() & 7u) it.graph.push_back(0);
    for (const auto &x : os) put(it.graph, x);
    for (const auto &x : ol) put(it.graph, x);
    if (!osk_fxg_bind(it.graph.data(), (u32)it.graph.size())) { it.graph.clear(), it.states.clear(); it.log += "    bad graph\n"; }
}

}  // namespace

int main(int argc, char **argv) {
    std::string data = default_skyrim_data_dir(), out, models, variants, tex_list;
    unsigned threads = 0;
    bool verbose = false;
    for (int i = 1; i < argc; i++) {
        const std::string a = argv[i];
        if (a == "--data" && i + 1 < argc) data = argv[++i];
        else if (a == "--out" && i + 1 < argc) out = argv[++i];
        else if (a == "--models" && i + 1 < argc) models = argv[++i];
        else if (a == "--tex-list" && i + 1 < argc) tex_list = argv[++i];
        else if (a == "--variants" && i + 1 < argc) variants = argv[++i];
        else if (a == "--threads" && i + 1 < argc) threads = (unsigned)std::atoi(argv[++i]);
        else if (a == "-v") verbose = true;
        else out.clear(), i = argc;
    }
    if (out.empty()) {
        std::fprintf(stderr, "usage: osk-fxstates --data <Skyrim/Data> --out fxstates.osk [--variants mesh_variants.txt] [--models models.txt] [--tex-list t.txt] [--threads n] [-v]\n");
        return 2;
    }
    BsaSet meshes, graphs;
    std::string err;
    if (!meshes.open_data_dir(data, {"Meshes"}, &err) || !graphs.open_data_dir(data, {"Animations"}, &err)) {
        std::fprintf(stderr, "error: %s\n", err.c_str());
        return 1;
    }
    BehaviorRest rest([&](const std::string &p, std::vector<u8> &b) { std::string e; return graphs.find(p) && graphs.extract(p, b, &e); });
    std::vector<Item> items;
    for (const std::string &p : meshes.list("meshes/"))
        if (ends_with(p, ".nif") && p.compare(0, 15, "meshes/terrain/") != 0 && p.compare(0, 11, "meshes/lod/") != 0) {
            Item it;
            it.model = p;
            items.push_back(std::move(it));
        }
    parallel_for(items.size(), threads, [&](size_t i) {
        std::vector<u8> d;
        std::string e;
        if (!meshes.extract(items[i].model, d, &e)) return;
        const std::vector<BehaviorMachine> m = rest.machines(items[i].model, d);
        if (!m.empty()) convert(items[i], d, m);
    });
    std::map<std::string, std::vector<std::string>> other; // model -> the same with other textures
    if (!variants.empty()) {
        oskv::Variants v;
        if (!v.load(variants)) { std::fprintf(stderr, "error: cannot read %s\n", variants.c_str()); return 1; }
        for (const auto &kv : v.by_path) other[kv.second.model].push_back(kv.first);
    }
    osk::PakWriter pak;
    if (!pak.open(out)) { std::fprintf(stderr, "error: cannot create %s\n", out.c_str()); return 1; }
    FILE *lst = models.empty() ? nullptr : std::fopen(models.c_str(), "wb");
    if (!models.empty() && !lst) { std::fprintf(stderr, "error: cannot write %s\n", models.c_str()); return 1; }
    size_t n = 0, ns = 0, bytes = 0;
    std::map<u64, const std::vector<u8> *> table;
    for (const Item &it : items) {
        if (it.graph.empty()) continue;
        n++;
        if (verbose) std::printf("%s\n%s", it.model.c_str(), it.log.c_str());
        table[key_of(it.model)] = &it.graph;
        for (const std::string &o : other[it.model]) table[key_of(o)] = &it.graph;
        for (const State &s : it.states) {
            if (lst && s.particles)
                std::fprintf(lst, "%s\t%s\t%s\t%s\n", s.path.c_str(), it.model.c_str(), s.sequences.c_str(), s.instead ? "-" : joined(it.rest).c_str());
            if (s.payload.empty()) continue;
            pak.add(key_of(s.path), OSK_ASSET_MESH, s.payload.data(), s.payload.size(), s.path);
            ns++, bytes += s.payload.size();
        }
    }
    if (lst) std::fclose(lst);
    if (!tex_list.empty()) {
        std::set<std::string> tex;
        for (const Item &it : items)
            if (!it.graph.empty()) tex.insert(it.textures.begin(), it.textures.end());
        FILE *f = std::fopen(tex_list.c_str(), "wb");
        if (!f) { std::fprintf(stderr, "error: cannot write %s\n", tex_list.c_str()); return 1; }
        for (const std::string &t : tex) std::fprintf(f, "%s\n", t.c_str());
        std::fclose(f);
    }
    std::vector<u8> all;
    put(all, OskFxTable{OSK_FXG_TABLE_MAGIC, OSK_FXG_VERSION, (u32)table.size(), 0});
    all.resize(all.size() + table.size() * sizeof(OskFxTableRow));
    size_t row = 0;
    for (const auto &t : table) {
        const OskFxTableRow r{t.first, (u32)all.size(), (u32)t.second->size()};
        std::memcpy(all.data() + sizeof(OskFxTable) + row++ * sizeof r, &r, sizeof r);
        all.insert(all.end(), t.second->begin(), t.second->end());
        while (all.size() & 7u) all.push_back(0);
    }
    pak.add(key_of(OSK_FXG_KEY_PATH), OSK_ASSET_RECORDS, all.data(), all.size(), OSK_FXG_KEY_PATH);
    if (!pak.finish()) { std::fprintf(stderr, "error: writing %s failed\n", out.c_str()); return 1; }
    std::printf("osk-fxstates: %zu models with a graph, %zu state models, %.1f MB, table %.0f KB -> %s\n", n, ns, (double)bytes / 1048576.0, (double)all.size() / 1024.0, out.c_str());
    return 0;
}
