// osk-mesh: NIF/BTR/BTO (from BSAs) -> meshes.osk (OSKM payloads) + validation reports, optionally
// followed by conversion of the referenced texture closure into textures.osk.
//   osk-mesh [--data DIR | --bsa a.bsa ...] [--list meshes_needed.txt]... [--prefix p]... [--all]
//            [--out meshes.osk] [--report PREFIX] [--threads N] [--no-optimize]
//            [--tangents auto|computed|source] [--skinned-node-pose] [--node-pose-list file] [--no-lod] [--lod-levels N] [--lod-blocks] [--no-lod-cell-ranges] [--no-weld] [--overdraw] [--no-matanim] [--quivers] [--picked [--plugins a,b]]
//            [--textures [--tex-out textures.osk] [--tex-list textures_needed.txt]... [--tex-bsa t.bsa]...]
// Defaults: Skyrim LE Data dir, outputs in ~/OpenSK-Vita-data/.
#include "bsa.h"
#include "esm_reader.h"
#include "hkx.h"
#include "hkx_bsa.h"
#include "nif_parts.h"
#include "mesh.h"
#include "placed_pose.h"
#include "plugin_list.h"
#include "prop_graph.h"
#include "texture_driver.h"
#include "util.h"

#include "common/pak_writer.h"

#include <osk/hash.h>
#include <osk/pak.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <thread>

using namespace oska;

static std::string norm_mesh_path(const std::string &s) {
    std::string p = norm_path(s);
    if (!starts_with(p, "meshes/")) p = "meshes/" + p;
    return p;
}

static int usage() {
    std::fprintf(stderr,
                 "usage: osk-mesh [--outdir DIR] [--data DIR | --bsa a.bsa ...] [--list file]... [--prefix p]... [--all]\n"
                 "                [--out meshes.osk] [--report PREFIX] [--threads N] [--no-optimize]\n"
                 "                [--tangents auto|computed|source] [--skinned-node-pose] [--node-pose-list file]\n"
                 "                [--textures] [--tex-out textures.osk] [--tex-list file]... [--tex-bsa t.bsa]...\n");
    return 2;
}

// Where an animation leaves a skeleton's bones: the meshes are baked so (MeshOptions::pose).
static bool load_pose(const std::string &archive, const std::string &skeleton, const std::string &anim, MeshOptions &opt) {
    using namespace oskanim;
    HkxBsa bsa;
    HkxPack sp, ap;
    std::vector<u8> d;
    std::vector<HkxSkeleton> sks;
    HkxSplineAnim an;
    HkxBinding bind;
    std::string err = "not found";
    const HkxBsaFile *sf = nullptr, *af = nullptr;
    if (!bsa.open(archive, &err) || !(sf = bsa.find(skeleton)) || !(af = bsa.find(anim)) || !bsa.extract(*sf, d, &err) || !sp.parse(std::move(d), &err) ||
        !hkx_read_skeletons(sp, sks, &err) || sks.empty() || !bsa.extract(*af, d, &err) || !ap.parse(std::move(d), &err) ||
        !hkx_read_animation(ap, an, bind, &err)) {
        std::fprintf(stderr, "--pose: %s\n", err.c_str());
        return false;
    }
    for (u32 t = 0; t < an.num_tracks; t++) {
        const s32 b = bind.track_to_bone.empty() ? (s32)t : bind.track_to_bone[t];
        if (b < 0 || b >= (s32)sks[0].bones.size()) continue;
        double p[3], q[4], s[3];
        an.eval(t, an.duration, p, q, s);
        const double x = q[0], y = q[1], z = q[2], w = q[3];
        opt.pose[sks[0].bones[b]] = {(f32)(1 - 2 * (y * y + z * z)), (f32)(2 * (x * y - w * z)), (f32)(2 * (x * z + w * y)), (f32)p[0],
                                     (f32)(2 * (x * y + w * z)), (f32)(1 - 2 * (x * x + z * z)), (f32)(2 * (y * z - w * x)), (f32)p[1],
                                     (f32)(2 * (x * z - w * y)), (f32)(2 * (y * z + w * x)), (f32)(1 - 2 * (x * x + y * y)), (f32)p[2]};
    }
    opt.skinned_node_pose = true;
    std::printf("pose: %zu bones of %s\n", opt.pose.size(), anim.c_str());
    return true;
}

// The models of what can be picked: FLOR and TREE with something to give, as their forms are drawn (other textures: a variant).
// And of arrows, as stacks of each size: "<path>#<how many>". And of limp things that are no people
// (Kilkreath's corpses, game on a table), as each was left: "<path>#p<pose>", `poses`; what was picked of them: "#q". `posed`: whose.
static bool pickable_models(const std::string &data, std::string plugins, const oskv::Variants &variants, std::vector<std::string> &paths, std::map<std::string, PlacedPose> &poses,
                            std::map<u32, std::string> &posed) {
    namespace esm = osk::esm;
    esm::LoadOrder lo;
    esm::RecordData d;
    std::string err;
    plugins = esm::resolve_plugins_or_die(data, plugins);
    for (size_t p = 0; p < plugins.size();) {
        const size_t c = std::min(plugins.find(',', p), plugins.size());
        if (!lo.add_file(data + "/" + plugins.substr(p, c - p), &err)) { std::fprintf(stderr, "error: %s\n", err.c_str()); return false; }
        p = c + 1;
    }
    if (!lo.build(&err)) { std::fprintf(stderr, "error: %s\n", err.c_str()); return false; }
    for (const esm::Record &r : lo.records()) {
        if (r.type == esm::tag("REFR") && lo.winner(r.form_id) == &r && !r.deleted() && lo.read(r, d)) {
            const esm::Subrecord *x = d.find(esm::tag("XRGD"));
            const esm::Subrecord *of = x ? d.find(esm::tag("NAME")) : nullptr;
            u32 base = 0;
            if (of && of->size >= 4) std::memcpy(&base, of->data, 4);
            const esm::Record *b = base ? lo.winner(lo.resolve(r.plugin, base)) : nullptr;
            PlacedPose o;
            if (!b || (b->type != esm::tag("CONT") && b->type != esm::tag("MSTT") && b->type != esm::tag("STAT") && b->type != esm::tag("FLOR")) || variants.by_base.count(b->form_id)) continue;
            if (!pose_rows(x->data, x->size, o, 200.f) || o.parts.size() < 2 || !lo.read(*b, d)) continue;
            const std::string model = esm::normalize_asset_path(std::string(d.zstring(esm::tag("MODL"))), "meshes/");
            if (model.empty()) continue;
            u64 h = OSK_FNV64_OFFSET; // (many were copied from one another)
            for (const std::vector<f32> *v : {&o.at, &o.turn})
                for (f32 w : *v) {
                    const s32 q = (s32)std::lround(w * (v == &o.at ? 10.f : 100.f));
                    h = osk_fnv1a64(&q, sizeof q, h);
                }
            char end[20];
            std::snprintf(end, sizeof end, "#p%016llx", (unsigned long long)h);
            posed[r.form_id] = model + end;
            if (!poses.emplace(model + end, o).second) continue;
            paths.push_back(model + end);
            if (b->type == esm::tag("FLOR")) end[1] = 'q', paths.push_back(model + end), poses[model + end] = o;
            continue;
        }
        if (r.type == esm::tag("AMMO") && lo.winner(r.form_id) == &r && !r.deleted() && lo.read(r, d)) {
            const std::string model = esm::normalize_asset_path(std::string(d.zstring(esm::tag("MODL"))), "meshes/");
            for (int n = 1; n <= OSK_STACK_MAX && !model.empty(); n++) paths.push_back(model + "#" + std::to_string(n));
            continue;
        }
        if ((r.type != esm::tag("FLOR") && r.type != esm::tag("TREE")) || lo.winner(r.form_id) != &r || r.deleted() || !lo.read(r, d)) continue;
        const esm::Subrecord *gives = d.find(esm::tag("PFIG"));
        const std::string model = esm::normalize_asset_path(std::string(d.zstring(esm::tag("MODL"))), "meshes/");
        if (!gives || gives->size < 4 || !std::count_if(gives->data, gives->data + 4, [](u8 b) { return b != 0; }) || model.empty()) continue;
        const auto v = variants.by_base.find(r.form_id);
        paths.push_back(v == variants.by_base.end() ? model : v->second);
    }
    return true;
}

int main(int argc, char **argv) {
    std::string plugins = osk::esm::kDefaultPlugins;
    std::string data = default_skyrim_data_dir(), outdir = default_out_dir();
    std::string out, report, tex_out;
    oskv::Variants variants;
    std::vector<std::string> bsas, tex_bsas, lists, tex_lists, prefixes;
    std::string pose_skeleton, pose_anim;
    std::set<std::string> node_pose;
    std::map<std::string, PlacedPose> poses;
    std::map<u32, std::string> posed;
    bool all = false, textures = false;
    unsigned threads = oska::default_threads();
    MeshOptions opt;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        auto next = [&]() -> std::string {
            if (i + 1 >= argc) { std::fprintf(stderr, "missing value for %s\n", a.c_str()); std::exit(2); }
            return argv[++i];
        };
        if (a == "--data") data = next();
        else if (a == "--outdir") outdir = next();
        else if (a == "--bsa") bsas.push_back(next());
        else if (a == "--tex-bsa") tex_bsas.push_back(next());
        else if (a == "--list") lists.push_back(next());
        else if (a == "--variants") { if (!variants.load(next())) { std::fprintf(stderr, "cannot read --variants\n"); return 1; } }
        else if (a == "--tex-list") tex_lists.push_back(next());
        else if (a == "--prefix") prefixes.push_back(norm_mesh_path(next()));
        else if (a == "--all") all = true;
        else if (a == "--out") out = next();
        else if (a == "--report") report = next();
        else if (a == "--threads") threads = std::max(1, std::atoi(next().c_str()));
        else if (a == "--no-optimize") opt.optimize = false;
        else if (a == "--no-lod") opt.lod_levels = 0;                                    // T-E6
        else if (a == "--no-matanim") opt.matanim = false;                               // T-FXANIM
        else if (a == "--no-subsurface") opt.skin_subsurface = false;                    // T-CHARS2 [v1.8]
        else if (a == "--layer-parallax") opt.layer_parallax = true;                     // C6 [v1.11], opt-in
        else if (a == "--no-lod-cell-ranges") opt.lod_cell_ranges = false;
        else if (a == "--quivers") opt.quivers = true, opt.lod_levels = 0; // quivers that lose arrows: under key ^ OSK_QUIVER_KEY
        else if (a == "--picked") opt.picked = true; // plants once they are picked: under key ^ OSK_PICKED_KEY
        else if (a == "--plugins") plugins = next();
        else if (a == "--balls") opt.balls = true;
        else if (a == "--sun-split") opt.sun_split = true; // an overlay: only the models it changes are written
        else if (a == "--lod-blocks") opt.lod_blocks = true;                             // T-D1: .btr/.bto LOD levels
        else if (a == "--lod-levels") opt.lod_levels = (u32)std::atoi(next().c_str());   // T-E6, 0..2
        else if (a == "--no-weld") opt.weld = false;                                     // T-E6
        else if (a == "--lod-normal-weight") opt.lod_normal_weight = (f32)std::atof(next().c_str()); // T-E6
        else if (a == "--overdraw") opt.overdraw = true;                                 // T-E6: pre-E6 order
        else if (a == "--skinned-node-pose") opt.skinned_node_pose = true;
        else if (a == "--node-pose-list") { // models whose skinned shapes take the NIF node pose (loading-screen art)
            for (const std::string &m : read_lines(next())) node_pose.insert(norm_mesh_path(m));
        }
        else if (a == "--pose") pose_skeleton = next(), pose_anim = next();  // .hkx files in Skyrim - Animations.bsa: as it ends
        else if (a == "--no-skinned") opt.bake_skinned = false;
        else if (a == "--textures") textures = true;
        else if (a == "--tex-out") tex_out = next();
        else if (a == "--tangents") {
            std::string v = next();
            opt.tangents = v == "computed" ? TangentSource::Computed : v == "source" ? TangentSource::Source : TangentSource::Auto;
        } else return usage();
    }
    make_dirs(outdir);
    if (out.empty()) out = outdir + "/meshes.osk";
    if (report.empty()) report = outdir + "/meshes_report";
    if (tex_out.empty()) tex_out = outdir + "/textures.osk";

    BsaSet set;
    std::string err;
    if (bsas.empty()) {
        if (!set.open_data_dir(data, {"Meshes"}, &err)) { std::fprintf(stderr, "error: %s\n", err.c_str()); return 1; }
    } else {
        for (auto &b : bsas)
            if (!set.add(b, &err)) { std::fprintf(stderr, "error: %s\n", err.c_str()); return 1; }
    }

    BsaSet graphs; // which clip a placed thing stands in
    const bool graphed = bsas.empty() && graphs.open_data_dir(data, {"Animations"}, &err);

    if (!pose_anim.empty() && !load_pose(data + "/Skyrim - Animations.bsa", pose_skeleton, pose_anim, opt)) return 1;

    std::vector<std::string> paths;
    for (auto &l : lists) {
        auto lines = read_lines(l);
        if (lines.empty()) std::fprintf(stderr, "warning: list %s empty or missing\n", l.c_str());
        for (auto &s : lines) paths.push_back(norm_mesh_path(s));
    }
    if (opt.picked && !pickable_models(data, plugins, variants, paths, poses, posed)) return 1;
    if (all) prefixes.push_back("meshes/");
    for (auto &p : prefixes)
        for (auto &s : set.list(p))
            if (ends_with(s, ".nif") || ends_with(s, ".btr") || ends_with(s, ".bto")) paths.push_back(s);
    std::sort(paths.begin(), paths.end());
    paths.erase(std::unique(paths.begin(), paths.end()), paths.end());
    if (paths.empty()) { std::fprintf(stderr, "nothing to convert (use --list/--prefix/--all)\n"); return usage(); }

    Timer timer;
    osk::PakWriter pak;
    if (!pak.open(out)) { std::fprintf(stderr, "error: cannot create %s\n", out.c_str()); return 1; }

    // aggregates
    size_t ok = 0, failed = 0, missing = 0, empty = 0;
    u64 cell_meshes = 0, cell_bytes = 0;
    u64 src_bytes = 0, out_bytes = 0, tot_v = 0, tot_i = 0, tot_sub = 0, tot_src_v = 0, tot_src_t = 0;
    u64 degenerate = 0, zero_area = 0, index_errors = 0, skinned = 0, collision = 0, hidden = 0, particles = 0;
    u64 tan_cmp = 0, from_src = 0, computed = 0, msn = 0, lod_nm_drop = 0, nm_meshes = 0, split_meshes = 0;
    double dot_t = 0, dot_b = 0, acmr_b = 0, acmr_a = 0, acmr16_a = 0;
    u64 weld_removed = 0, lod_meshes[3] = {0, 0, 0}, lod_base_tris = 0, lod_tris[2] = {0, 0}; // T-E6
    f32 max_quant_nonlod = 0;
    std::string max_quant_nonlod_path;
    f32 max_quant = 0, max_rel_quant = 0, max_uv_err = 0, max_bounds_err = 0, uv_abs_max = 0;
    std::string max_quant_path, max_uv_path;
    u64 uv_over16 = 0, uv_over64 = 0, uv_clamped = 0, uv_recentered = 0, uv_err_1024 = 0;
    std::map<std::string, u64> block_types, unhandled, shader_blocks;
    std::map<std::string, u64> mat_flags, shader_classes;
    std::set<std::string> tex_closure;
    std::vector<std::string> uv_clamped_list;
    std::vector<std::string> fail_list, missing_list, empty_list, validate_fail;
    static const char *flag_names[] = {"ALPHA_TEST", "ALPHA_BLEND", "TWO_SIDED", "VERTEX_COLOR", "VERTEX_ALPHA",
                                       "NORMAL_MAP", "GLOW", "ENV_MAP", "SPECULAR", "EFFECT", "TREE_ANIM", "DECAL",
                                       "NO_ZWRITE", "SKY", "WATER", "HAS_SKIN_TINT", "MODEL_SPACE_NORMALS",
                                       "REFRACTION", "EFFECT_FALLOFF", "SOFT_EFFECT", "EFFECT_LIT", "PALETTE_COLOR",
                                       "PALETTE_ALPHA", "SOFT_LIGHT", "RIM_LIGHT", "SHADER_ANIM"};
    const int kFlagNames = (int)(sizeof flag_names / sizeof flag_names[0]);
    u64 skip_editor = 0, skip_emitter = 0, skip_noshader = 0, refraction = 0, animated = 0, billboard = 0, lod_nm_kept = 0, baked = 0, blood_own = 0, blood_made = 0;
    MatAnimStats matanim;  // T-FXANIM [v1.7]
    u64 matanim_meshes = 0, matanim_materials = 0;
    u64 layer_parallax = 0;  // C6 [v1.11]
    f32 baked_max_off = 0;
    std::string baked_max_path;
    std::vector<std::string> posed_list;  // baked skinned meshes whose NIF pose differs from bind (> 1 unit)
    std::vector<std::string> nonrender_list, rootxf_list;
    static const char *class_names[] = {"LIT", "LIT_NM", "FOLIAGE", "EFFECT", "SKIN", "HAIR", "WATER", "SKY", "LOD", "FACEGEN"};

    std::string json = "{\n  \"meshes\": [\n";
    bool first = true;
    struct Item {
        std::string path, err;
        bool missing = false, ok = false;
        u64 src = 0;
        MeshResult res;
    };
    const size_t kChunk = 512;
    std::set<std::string> done; // poses with a mesh
    const auto posed_key = [](std::string path) { // (what was picked of it: the same, ^ OSK_PICKED_KEY)
        path[path.rfind('#') + 1] = 'p';
        return osk_path_key(path.c_str());
    };
    for (size_t c0 = 0; c0 < paths.size(); c0 += kChunk) {
        size_t cn = std::min(kChunk, paths.size() - c0);
        std::vector<Item> items(cn);
        parallel_for(cn, threads, [&](size_t i) {
            Item &it = items[i];
            it.path = paths[c0 + i];
            MeshOptions iopt = opt;
            std::string model = oskv::model_of(it.path);
            const size_t special = opt.picked ? it.path.rfind('#') : std::string::npos;
            const auto pose = poses.find(it.path);
            if (special != std::string::npos) {
                iopt.picked = it.path[special + 1] == 'q', model = it.path.substr(0, special);
                if (pose == poses.end()) iopt.lod_levels = 0, iopt.stack = (u32)std::atoi(it.path.c_str() + special + 1);
            }
            if (node_pose.count(model)) iopt.skinned_node_pose = true;
            if (model != it.path && special == std::string::npos) {
                auto v = variants.by_path.find(it.path);
                if (v == variants.by_path.end()) { it.missing = true; return; }
                iopt.variant = &v->second;
            }
            if (!find_model(set, model)) { it.missing = true; return; }
            std::vector<u8> d;
            if (!extract_model(set, model, d, &it.err)) return;
            it.src = d.size();
            if (pose != poses.end()) {
                NifFile nif;
                NifParseOptions po;
                po.collision = po.skinned = true;
                if (!nif_parse(d.data(), d.size(), po, nif, it.err)) return;
                // (a corpse of one piece has no bones to bend, and is as its model has it)
                if (nif.collisions.size() != pose->second.parts.size() || !std::any_of(nif.geoms.begin(), nif.geoms.end(), [](const NifGeom &g) { return g.skinned; })) { it.ok = true; return; }
                for (size_t k = 0; k < nif.collisions.size(); k++) pose_local(pose->second, k, iopt.pose[nif.collisions[k].owner_name].data());
                iopt.skinned_node_pose = true;
            }
            if (graphed) iopt.clips = placed_clips(graphs, model, d);
            it.ok = convert_nif(d.data(), d.size(), model, iopt, it.res, it.err);
            if (it.ok) {
                std::string v = validate_oskm(it.res.payload.data(), it.res.payload.size());
                if (!v.empty()) { it.ok = false; it.err = "validation: " + v; }
            }
        });
        for (Item &it : items) {
            if (it.missing) { missing++; missing_list.push_back(it.path); continue; }
            const MeshStats &s = it.res.stats;
            for (auto &kv : s.block_types) block_types[kv.first] += kv.second;
            for (auto &kv : s.unhandled_blocks) unhandled[kv.first] += kv.second;
            skinned += s.skinned_skipped;
            collision += s.collision_objects;
            hidden += s.hidden_skipped;
            if (s.root_xf_dropped) rootxf_list.push_back(it.path);
            particles += s.particle_skipped;
            skip_editor += s.skipped_editor_markers;
            skip_emitter += s.skipped_emitter_meshes;
            skip_noshader += s.skipped_no_shader;
            if (!it.ok) {
                if (it.err == "no renderable geometry") {
                    nonrender_list.push_back(it.path);
                } else if (it.err == "no static geometry") {
                    empty++;
                    empty_list.push_back(it.path + fmt(" (skinned %u, particles %u)", s.skinned_skipped, s.particle_skipped));
                } else {
                    failed++;
                    fail_list.push_back(it.path + ": " + it.err);
                }
                continue;
            }
            if (opt.sun_split && !s.sun_tris) continue;
            const size_t special = opt.picked ? it.path.rfind('#') : std::string::npos;
            const bool lies = poses.count(it.path) && !it.res.payload.empty() && s.skinned_pose_max_offset > 8.f && (it.path[special + 1] == 'p' || s.picked);
            if (special != std::string::npos && !lies && (poses.count(it.path) || !s.picked)) continue;
            if (opt.picked && !s.picked && !lies) { std::printf("picked: %s keeps its look\n", it.path.c_str()); continue; }
            if (lies && it.path[special + 1] == 'p') done.insert(it.path);
            if (lies) pak.add(posed_key(it.path) ^ (it.path[special + 1] == 'q' ? OSK_PICKED_KEY : 0), OSK_ASSET_MESH, it.res.payload.data(), it.res.payload.size(), it.path);
            else if (special != std::string::npos) pak.add(osk_path_key(it.path.substr(0, special).c_str()) ^ OSK_STACK_KEY(std::atoi(it.path.c_str() + special + 1)), OSK_ASSET_MESH, it.res.payload.data(), it.res.payload.size(), it.path);
            else pak.add(osk_path_key(it.path.c_str()) ^ (opt.quivers ? OSK_QUIVER_KEY : opt.picked ? OSK_PICKED_KEY : 0), OSK_ASSET_MESH, it.res.payload.data(), it.res.payload.size(), it.path);
            ok++;
            cell_meshes += s.lod_cell_bytes != 0;
            cell_bytes += s.lod_cell_bytes;
            src_bytes += it.src;
            out_bytes += it.res.payload.size();
            tot_v += s.vertices;
            tot_i += s.indices;
            tot_sub += s.submeshes;
            tot_src_v += s.src_vertices;
            tot_src_t += s.src_triangles;
            degenerate += s.degenerate_dropped;
            zero_area += s.zero_area_tris;
            index_errors += s.index_errors;
            tan_cmp += s.tangent_compared;
            dot_t += s.dot_tan_sum;
            dot_b += s.dot_bitan_sum;
            from_src += s.tangents_from_source;
            computed += s.tangents_computed;
            msn += s.model_space_normals;
            lod_nm_drop += s.lod_normal_maps_dropped;
            lod_nm_kept += s.lod_normal_maps_kept;
            refraction += s.refraction_materials;
            layer_parallax += s.layer_parallax_materials;
            animated += s.animated_shapes;
            matanim.add(s.matanim);  // T-FXANIM
            matanim_meshes += s.matanim_materials > 0;
            matanim_materials += s.matanim_materials;
            billboard += s.billboard_shapes;
            blood_own += s.weapon_blood_shapes, blood_made += s.weapon_blood_made; // issue #4
            baked += s.skinned_baked;
            if (s.skinned_pose_max_offset > baked_max_off) { baked_max_off = s.skinned_pose_max_offset; baked_max_path = it.path; }
            if (s.skinned_pose_max_offset > 1.f) posed_list.push_back(it.path + fmt(" (%.1f)", s.skinned_pose_max_offset));
            nm_meshes += s.vertex_format == OSK_VF_STATIC_NM;
            split_meshes += s.submeshes > s.materials;
            for (auto &kv : s.shader_blocks) shader_blocks[kv.first] += kv.second;
            if (s.quant_max_err > max_quant) { max_quant = s.quant_max_err; max_quant_path = it.path; }
            if (!is_lod_mesh_path(it.path) && s.quant_max_err > max_quant_nonlod) {
                max_quant_nonlod = s.quant_max_err;
                max_quant_nonlod_path = it.path;
            }
            acmr_b += s.acmr_before_sum;
            acmr_a += s.acmr_after_sum;
            acmr16_a += s.acmr16_after_sum;
            weld_removed += s.weld_removed;
            lod_meshes[s.lod_levels < 3 ? s.lod_levels : 2]++;
            if (s.lod_levels) {
                lod_base_tris += s.indices / 3;
                lod_tris[0] += s.lod_tris[0];
                lod_tris[1] += s.lod_levels > 1 ? s.lod_tris[1] : s.lod_tris[0];
            }
            f32 ext = 0;
            for (int k = 0; k < 3; k++) ext = std::max(ext, s.src_max[k] - s.src_min[k]);
            if (ext >= 1.f) max_rel_quant = std::max(max_rel_quant, s.quant_max_err / ext);
            if (s.uv_half_max_err > max_uv_err) { max_uv_err = s.uv_half_max_err; max_uv_path = it.path; }
            f32 uvm = std::max(std::max(std::fabs(s.uv_min[0]), std::fabs(s.uv_max[0])),
                               std::max(std::fabs(s.uv_min[1]), std::fabs(s.uv_max[1])));
            uv_abs_max = std::max(uv_abs_max, uvm);
            uv_over16 += uvm > 16;
            uv_over64 += uvm > 64;
            max_bounds_err = std::max(max_bounds_err, s.bounds_err);
            uv_clamped += s.uv_clamped;
            uv_recentered += s.uv_recentered;
            uv_err_1024 += s.uv_half_max_err > 1.f / 1024.f;
            if (s.uv_clamped) uv_clamped_list.push_back(it.path + fmt(" (%u)", s.uv_clamped));
            for (auto &m : it.res.materials) {
                for (int b = 0; b < kFlagNames; b++)
                    if (m.flags & (1u << b)) mat_flags[flag_names[b]]++;
                shader_classes[m.shader_class < 10 ? class_names[m.shader_class] : "?"]++;
            }
            for (auto &t : it.res.textures) tex_closure.insert(t);
            json += std::string(first ? "" : ",\n") +
                    fmt("    {\"path\":\"%s\",\"fmt\":%u,\"v\":%u,\"i\":%u,\"sub\":%u,\"mat\":%u,\"geoms\":%u,"
                        "\"src_v\":%u,\"src_t\":%u,\"degenerate\":%u,\"zero_area\":%u,\"index_errors\":%u,"
                        "\"skinned\":%u,\"collision\":%u,\"quant_err\":%.5g,\"quant_step\":[%.5g,%.5g,%.5g],"
                        "\"uv_min\":[%.4g,%.4g],\"uv_max\":[%.4g,%.4g],\"uv_half_err\":%.4g,\"bounds_err\":%.5g,"
                        "\"src_min\":[%.3f,%.3f,%.3f],\"src_max\":[%.3f,%.3f,%.3f],\"tex\":%zu,\"bytes\":%zu,"
                        "\"animated_shapes\":%u,\"editor_markers_dropped\":%u,\"refraction\":%u}",
                        json_escape(it.path).c_str(), s.vertex_format, s.vertices, s.indices, s.submeshes, s.materials,
                        s.geoms, s.src_vertices, s.src_triangles, s.degenerate_dropped, s.zero_area_tris,
                        s.index_errors, s.skinned_skipped, s.collision_objects, s.quant_max_err, s.quant_step[0],
                        s.quant_step[1], s.quant_step[2], s.uv_min[0], s.uv_min[1], s.uv_max[0], s.uv_max[1],
                        s.uv_half_max_err, s.bounds_err, s.src_min[0], s.src_min[1], s.src_min[2], s.src_max[0],
                        s.src_max[1], s.src_max[2], it.res.textures.size(), it.res.payload.size(), s.animated_shapes,
                        s.skipped_editor_markers, s.refraction_materials);
            first = false;
        }
        std::fprintf(stderr, "\r  meshes %zu/%zu", std::min(paths.size(), c0 + cn), paths.size());
    }
    std::fprintf(stderr, "\n");
    std::vector<OskPosedRef> refs;
    for (const auto &p : posed)
        if (done.count(p.second)) refs.push_back({p.first, (u32)posed_key(p.second), (u32)(posed_key(p.second) >> 32)});
    if (!refs.empty()) pak.add(osk_path_key(OSK_POSED_KEY_PATH), OSK_ASSET_RAW, refs.data(), refs.size() * sizeof refs[0], OSK_POSED_KEY_PATH);
    if (!refs.empty()) std::printf("posed: %zu things lie as they were left, %zu poses\n", refs.size(), done.size());
    pak.finish();
    double secs = timer.sec();

    // texture closure list (always written; consumed by osk-tex --list or --textures below)
    std::string closure_txt;
    for (auto &t : tex_closure) closure_txt += t + "\n";
    write_text(outdir + "/textures_referenced.txt", closure_txt);
    // meshes whose only shapes are never drawn in game (EditorMarker / emitter): osk-world treats refs to them as
    // markers (no draw) when this list sits next to the mesh pak.
    std::string nonrender_txt;
    for (auto &n : nonrender_list) nonrender_txt += n + "\n";
    write_text(outdir + "/meshes_nonrender.txt", nonrender_txt);

    auto jlist = [](const std::vector<std::string> &v) {
        std::string s = "[";
        for (size_t i = 0; i < v.size(); i++) s += (i ? "," : "") + std::string("\"") + json_escape(v[i]) + "\"";
        return s + "]";
    };
    auto jmap = [](const std::map<std::string, u64> &m) {
        std::string s = "{";
        bool f = true;
        for (auto &kv : m) { s += fmt("%s\"%s\":%llu", f ? "" : ",", json_escape(kv.first).c_str(), (unsigned long long)kv.second); f = false; }
        return s + "}";
    };
    json += "\n  ],\n";
    json += "  \"failed\": " + jlist(fail_list) + ",\n";
    json += "  \"missing\": " + jlist(missing_list) + ",\n";
    json += "  \"no_static_geometry\": " + jlist(empty_list) + ",\n";
    json += "  \"uv_clamped\": " + jlist(uv_clamped_list) + ",\n";
    json += "  \"block_types\": " + jmap(block_types) + ",\n";
    json += "  \"unhandled_in_graph\": " + jmap(unhandled) + ",\n";
    json += "  \"shader_blocks\": " + jmap(shader_blocks) + ",\n";
    json += "  \"material_flags\": " + jmap(mat_flags) + ",\n";
    json += "  \"shader_classes\": " + jmap(shader_classes) + ",\n";
    json += fmt("  \"matanim\": {\"meshes\":%llu,\"materials\":%llu,\"tracks\":%u,\"keys\":%u,\"controllers\":%u,"
                "\"dropped\":%u,\"resampled\":%u},\n",
                (unsigned long long)matanim_meshes, (unsigned long long)matanim_materials, matanim.tracks, matanim.keys,
                matanim.controllers, matanim.dropped, matanim.resampled);
    json += fmt("  \"tangent_validation\": {\"compared\":%llu,\"mean_dot_computed_dPdu_vs_nif_Tangents\":%.4f,"
                "\"mean_dot_computed_dPdu_vs_nif_Bitangents\":%.4f,\"from_source\":%llu,\"computed\":%llu},\n",
                (unsigned long long)tan_cmp, tan_cmp ? dot_t / tan_cmp : 0.0, tan_cmp ? dot_b / tan_cmp : 0.0,
                (unsigned long long)from_src, (unsigned long long)computed);
    json += fmt("  \"summary\": {\"requested\":%zu,\"converted\":%zu,\"failed\":%zu,\"missing\":%zu,"
                "\"no_static_geometry\":%zu,\"src_bytes\":%llu,\"out_bytes\":%llu,\"vertices\":%llu,\"indices\":%llu,"
                "\"submeshes\":%llu,\"seconds\":%.2f,\"max_quant_err\":%.5g,\"max_rel_quant_err\":%.3g,"
                "\"max_uv_half_err\":%.4g,\"max_bounds_err\":%.5g,\"textures_referenced\":%zu}\n}\n",
                paths.size(), ok, failed, missing, empty, (unsigned long long)src_bytes, (unsigned long long)out_bytes,
                (unsigned long long)tot_v, (unsigned long long)tot_i, (unsigned long long)tot_sub, secs, max_quant,
                max_rel_quant, max_uv_err, max_bounds_err, tex_closure.size());
    write_text(report + ".json", json);

    std::string t;
    t += fmt("OSKM mesh conversion -> %s\n", out.c_str());
    t += fmt("requested %zu  converted %zu  failed %zu  missing %zu  no-static-geometry %zu\n", paths.size(), ok, failed,
             missing, empty);
    t += fmt("NIF %.1f MB -> OSKM %.1f MB  in %.2fs (%u threads)\n", src_bytes / 1048576.0, out_bytes / 1048576.0, secs,
             threads);
    t += fmt("vertices %llu (source %llu)  triangles %llu (source %llu)  submeshes %llu  STATIC_NM meshes %llu  split>65535 %llu\n",
             (unsigned long long)tot_v, (unsigned long long)tot_src_v, (unsigned long long)(tot_i / 3),
             (unsigned long long)tot_src_t, (unsigned long long)tot_sub, (unsigned long long)nm_meshes,
             (unsigned long long)split_meshes);
    t += fmt("degenerate dropped %llu  zero-area kept %llu  index errors %llu\n", (unsigned long long)degenerate,
             (unsigned long long)zero_area, (unsigned long long)index_errors);
    t += fmt("skipped: skinned shapes %llu, particle systems %llu, hidden %llu; collision objects (ignored) %llu\n",
             (unsigned long long)skinned, (unsigned long long)particles, (unsigned long long)hidden,
             (unsigned long long)collision);
    t += fmt("quantisation: max abs error %.4f units (%s), max relative %.2e of extent; bounds err max %.4f\n",
             max_quant, max_quant_path.c_str(), max_rel_quant, max_bounds_err);
    t += fmt("quantisation (non-LOD meshes): max abs error %.4f units (%s)\n", max_quant_nonlod,
             max_quant_nonlod_path.c_str());
    t += fmt("vertex cache ACMR (32-entry FIFO, triangle-weighted): before %.3f  after %.3f\n",
             tot_i ? acmr_b / (tot_i / 3.0) : 0.0, tot_i ? acmr_a / (tot_i / 3.0) : 0.0);
    t += fmt("T-E6: ACMR 16-entry FIFO after %.3f; weld merged %llu vertices; overdraw pass %s\n",
             tot_i ? acmr16_a / (tot_i / 3.0) : 0.0, (unsigned long long)weld_removed, opt.overdraw ? "on" : "off");
    t += fmt("T-LODRANGE [v1.9]: %llu L4 object meshes, %llu cell-table bytes (alignment excluded)\n",
             (unsigned long long)cell_meshes, (unsigned long long)cell_bytes);
    t += fmt("T-E6 [v1.5] mesh LODs: meshes with 0/1/2 levels %llu/%llu/%llu; in LOD meshes full %llu tris -> L1 %llu "
             "(%.1f%%) -> L2 %llu (%.1f%%)\n", (unsigned long long)lod_meshes[0], (unsigned long long)lod_meshes[1],
             (unsigned long long)lod_meshes[2], (unsigned long long)lod_base_tris, (unsigned long long)lod_tris[0],
             lod_base_tris ? 100.0 * lod_tris[0] / lod_base_tris : 0.0, (unsigned long long)lod_tris[1],
             lod_base_tris ? 100.0 * lod_tris[1] / lod_base_tris : 0.0);
    t += fmt("uv: max |uv| %.2f, meshes |uv|>16: %llu, >64: %llu, max half-float error %.5f (%s)\n", uv_abs_max,
             (unsigned long long)uv_over16, (unsigned long long)uv_over64, max_uv_err, max_uv_path.c_str());
    t += fmt("uv: submesh axes re-centred by an integer (wrap) %llu; meshes with half-float uv error > 1/1024 "
             "(0.5 texel @512): %llu\n", (unsigned long long)uv_recentered, (unsigned long long)uv_err_1024);
    t += fmt("uv components clamped (broken source UVs) %llu in %zu meshes:\n", (unsigned long long)uv_clamped,
             uv_clamped_list.size());
    for (auto &u : uv_clamped_list) t += "  " + u + "\n";
    t += fmt("tangents: from NIF %llu geoms, computed %llu; validation over %llu verts: mean dot(computed dP/du, "
             "nif 'Tangents') = %.4f, dot(.., nif 'Bitangents') = %.4f\n",
             (unsigned long long)from_src, (unsigned long long)computed, (unsigned long long)tan_cmp,
             tan_cmp ? dot_t / tan_cmp : 0.0, tan_cmp ? dot_b / tan_cmp : 0.0);
    t += fmt("model-space normal maps %llu, LOD normal maps kept (model space) %llu, dropped %llu, textures referenced %zu\n",
             (unsigned long long)msn, (unsigned long long)lod_nm_kept, (unsigned long long)lod_nm_drop, tex_closure.size());
    t += fmt("non-render shapes dropped: EditorMarker %llu, particle emitter meshes %llu, no shader property %llu; meshes with "
             "nothing left (meshes_nonrender.txt) %zu\n",
             (unsigned long long)skip_editor, (unsigned long long)skip_emitter, (unsigned long long)skip_noshader,
             nonrender_list.size());
    t += fmt("refraction materials %llu, shapes in ANIMATED submeshes %llu, BILLBOARD shapes %llu\n",
             (unsigned long long)refraction, (unsigned long long)animated, (unsigned long long)billboard);
    t += fmt("C6 [v1.11] multi-layer parallax materials (OSK_MAT_LAYER_PARALLAX): %llu\n", (unsigned long long)layer_parallax);
    t += fmt("issue #4 weapon blood (OSK_SUBMESH_WEAPON_BLOOD): %llu Weapon_Blood shapes of the NIFs, %llu blade shells made\n",
             (unsigned long long)blood_own, (unsigned long long)blood_made);
    t += fmt("T-FXANIM [v1.7] material animation: %llu meshes, %llu materials, %u tracks, %u keys (%u resampled, %u needed a "
             "coarser tolerance) from %u controllers; dropped %u:\n",
             (unsigned long long)matanim_meshes, (unsigned long long)matanim_materials, matanim.tracks, matanim.keys,
             matanim.resampled, matanim.tolerance_raised, matanim.controllers, matanim.dropped);
    for (auto &kv : matanim.dropped_why) t += fmt("  dropped %-60s %u\n", kv.first.c_str(), kv.second);
    for (auto &kv : matanim.targets) t += fmt("  track %-24s %u\n", kv.first.c_str(), kv.second);
    t += fmt("skinned shapes baked to static (SKIN_BAKED, bind pose) %llu; NIF node pose vs bind: max %.3f units (%s); "
             "meshes whose node pose is > 1 unit away from bind (%zu, applied to banners and --node-pose-list models only):\n",
             (unsigned long long)baked, baked_max_off, baked_max_path.c_str(), posed_list.size());
    for (auto &pl : posed_list) t += "  " + pl + "\n";
    t += "material flags (materials):\n";
    for (auto &kv : mat_flags) t += fmt("  %-26s %llu\n", kv.first.c_str(), (unsigned long long)kv.second);
    t += "shader classes (materials):\n";
    for (auto &kv : shader_classes) t += fmt("  %-10s %llu\n", kv.first.c_str(), (unsigned long long)kv.second);
    t += "shader property blocks (geometries):\n";
    for (auto &kv : shader_blocks) t += fmt("  %-30s %llu\n", kv.first.c_str(), (unsigned long long)kv.second);
    t += "block types met in scene graph but not converted:\n";
    for (auto &kv : unhandled) t += fmt("  %-40s %llu\n", kv.first.c_str(), (unsigned long long)kv.second);
    t += "all block types (count):\n";
    for (auto &kv : block_types) t += fmt("  %-40s %llu\n", kv.first.c_str(), (unsigned long long)kv.second);
    t += fmt("failed (%zu):\n", fail_list.size());
    for (auto &f : fail_list) t += "  " + f + "\n";
    t += fmt("missing (%zu):\n", missing_list.size());
    for (size_t i = 0; i < missing_list.size() && i < 200; i++) t += "  " + missing_list[i] + "\n";
    t += fmt("root node transform not applied (%zu):\n", rootxf_list.size());
    for (auto &n : rootxf_list) t += "  " + n + "\n";
    t += fmt("no renderable geometry (%zu):\n", nonrender_list.size());
    for (auto &n : nonrender_list) t += "  " + n + "\n";
    t += fmt("no static geometry (%zu):\n", empty_list.size());
    for (size_t i = 0; i < empty_list.size() && i < 100; i++) t += "  " + empty_list[i] + "\n";
    write_text(report + ".txt", t);

    std::printf("meshes: requested %zu converted %zu failed %zu missing %zu empty %zu | %.1f MB -> %.1f MB | %.2fs\n",
                paths.size(), ok, failed, missing, empty, src_bytes / 1048576.0, out_bytes / 1048576.0, secs);
    std::printf("wrote %s, %s.json/.txt, %s/textures_referenced.txt (%zu)\n", out.c_str(), report.c_str(),
                outdir.c_str(), tex_closure.size());

    if (textures) {
        BsaSet tset;
        if (tex_bsas.empty()) {
            if (!tset.open_data_dir(data, {"Textures"}, &err)) { std::fprintf(stderr, "error: %s\n", err.c_str()); return 1; }
        } else {
            for (auto &b : tex_bsas)
                if (!tset.add(b, &err)) { std::fprintf(stderr, "error: %s\n", err.c_str()); return 1; }
        }
        std::vector<std::string> tp(tex_closure.begin(), tex_closure.end());
        for (auto &l : tex_lists)
            for (auto &s : read_lines(l)) tp.push_back(norm_texture_path(s));
        TexOptions topt;
        TexBatchSummary ts = convert_textures(tset, tp, tex_out, outdir + "/textures_report", topt, threads);
        std::printf("textures: requested %zu converted %zu missing %zu failed %zu | %.1f MB -> %.1f MB | %.2fs\n",
                    ts.requested, ts.converted, ts.missing, ts.failed, ts.src_bytes / 1048576.0,
                    ts.out_bytes / 1048576.0, ts.seconds);
    }
    return failed ? 1 : 0;
}
