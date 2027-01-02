// osk-doors: the doors that swing -> doors.osk (osk/records_door.h): tables, a mesh for each moving part and for the
// frame, and the frame's collision. Owner: lead.
//
//   osk-doors --out doors.osk [--data <Skyrim/Data>] [--plugins Skyrim.esm,Update.esm] [--variants mesh_variants.txt] [--textures-needed list.txt] [-v]
//
// Opens the install READ-ONLY.
#include "plugin_list.h"
#include "prop_clips.h"
#include "prop_graph.h"
#include "prop_parts.h"
#include "bsa.h"
#include "collision.h"
#include "esm_reader.h"
#include "hkx.h"
#include "lock_clips.h"
#include "matanim.h"
#include "mesh.h"
#include "mesh_variants.h"
#include "nif_seq.h"
#include "records_convert.h"
#include "subrec_records.h"
#include "texture_driver.h"
#include "util.h"

#include "common/pak_writer.h"

#include <osk/hash.h>
#include <osk/records_door.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <strings.h>

using namespace osk;
using esm::Record;
using esm::RecordData;
using esm::Subrecord;
using esm::tag;

namespace {

using namespace oska::seq;
size_t up16(size_t v) { return (v + 15) & ~(size_t)15; }

struct Table {
    u32 type, row_size = 4;
    std::map<u32, std::vector<u8>> rows;
    std::vector<u32> lists;
    std::vector<u8> bytes() const {
        OskRecTableHeader h{};
        h.magic = OSK_RECORDS_MAGIC;
        h.version = OSK_RECORDS_VERSION;
        h.rec_type = type;
        h.count = (u32)rows.size();
        h.row_size = row_size;
        size_t off = sizeof h;
        h.keys_offset = (u32)off;
        h.rows_offset = (u32)(off = up16(off + rows.size() * 4));
        h.lists_offset = (u32)(off = up16(off + rows.size() * row_size));
        h.lists_count = (u32)lists.size();
        std::vector<u8> b(up16(off + lists.size() * 4), 0);
        std::memcpy(b.data(), &h, sizeof h);
        size_t i = 0;
        for (auto &r : rows) {
            std::memcpy(b.data() + h.keys_offset + i * 4, &r.first, 4);
            std::memcpy(b.data() + h.rows_offset + i * row_size, r.second.data(), row_size);
            i++;
        }
        if (!lists.empty()) std::memcpy(b.data() + h.lists_offset, lists.data(), lists.size() * 4);
        return b;
    }
};

// The Havok project a model names: dir, its folder. The animation that opens it (gates open, bridges lower, levers go
// down), on characterassets/skeleton.hkx; at most `most` seconds of it.
bool havok_sequence(const oska::BsaSet &bsa, const std::string &dir, f32 most, Sequence &q, std::string &why) {
    std::vector<u8> d;
    oskanim::HkxPack sp, ap;
    std::vector<oskanim::HkxSkeleton> sks;
    oskanim::HkxSplineAnim an;
    oskanim::HkxBinding bind;
    if (!bsa.extract(dir + "characterassets/skeleton.hkx", d, &why) || !sp.parse(d, &why) || !oskanim::hkx_read_skeletons(sp, sks, &why) || sks.empty()) return false;
    d.clear();
    for (const char *n : {"open", "lower", "down", "break"}) // break: a rigged rockfall's beam gives way
        if (bsa.find(dir + "animations/" + n + ".hkx")) {
            if (!bsa.extract(dir + "animations/" + n + ".hkx", d, &why)) return false;
            break;
        }
    if (d.empty() || !ap.parse(d, &why) || !oskanim::hkx_read_animation(ap, an, bind, &why)) return false;
    q.start = 0, q.stop = std::min(an.duration, most);
    const u32 n = std::max(2u, an.num_frames);
    for (u32 k = 0; k < an.num_tracks; k++) {
        const size_t bone = k < bind.track_to_bone.size() ? (size_t)bind.track_to_bone[k] : k;
        if (bone >= sks[0].bones.size() || (sks[0].parents[bone] < 0 && sks[0].bones.size() > 1)) continue;
        Track t;
        t.move.ncomp = 3, t.move.key_type = 1, t.move.key_count = n;
        for (u32 f = 0; f < n; f++) {
            const f32 at = an.duration * (f32)f / (f32)(n - 1);
            double p[3], r[4], s[3];
            an.eval(k, at, p, r, s);
            t.quat.push_back({at, (f32)r[3], (f32)r[0], (f32)r[1], (f32)r[2]});
            for (f32 v : {at, (f32)p[0], (f32)p[1], (f32)p[2]}) t.move.keys.push_back(v);
        }
        q.nodes.emplace(sks[0].bones[bone], t);
    }
    return !q.nodes.empty();
}

// How long the Havok project's animation `name` (close, raise ..) of a model's folder lasts, 0 = it has none.
f32 havok_seconds(const oska::BsaSet &bsa, const std::string &dir, const char *name) {
    std::vector<u8> d;
    std::string why;
    oskanim::HkxPack ap;
    oskanim::HkxSplineAnim an;
    oskanim::HkxBinding bind;
    if (!bsa.find(dir + "animations/" + name + ".hkx") || !bsa.extract(dir + "animations/" + name + ".hkx", d, &why) || !ap.parse(d, &why) ||
        !oskanim::hkx_read_animation(ap, an, bind, &why))
        return 0;
    return an.duration;
}

// Bounding sphere of some geometry (box centre).
void bound(const oska::NifFile &nif, f32 out[4]) {
    f32 lo[3] = {1e9f, 1e9f, 1e9f}, hi[3] = {-1e9f, -1e9f, -1e9f};
    for (const oska::NifGeom &g : nif.geoms)
        for (size_t i = 0; i < g.pos.size(); i++) lo[i % 3] = std::min(lo[i % 3], g.pos[i]), hi[i % 3] = std::max(hi[i % 3], g.pos[i]);
    f32 r = 0;
    for (int k = 0; k < 3; k++) out[k] = (lo[k] + hi[k]) / 2;
    for (const oska::NifGeom &g : nif.geoms)
        for (size_t i = 0; i + 2 < g.pos.size(); i += 3) {
            f32 s = 0;
            for (int k = 0; k < 3; k++) s += (g.pos[i + k] - out[k]) * (g.pos[i + k] - out[k]);
            r = std::max(r, s);
        }
    out[3] = std::sqrt(r);
}

// A model with a state before and one after (AnimIdle01 -> AnimTrans01 -> AnimIdle02), see osk/records_door.h.
struct Piece {
    oska::NifFile nif;  // its shapes, as they are when the fall begins
    f32 sphere[4];
    f32 on = 0, off = 1;
    std::vector<std::array<f32, 7>> keys; // centre, quaternion xyzw
};
struct SetPiece {
    std::map<std::string, std::array<f32, 12>> before, after;
    std::map<std::string, bool> shown_before, shown_after;
    std::vector<Piece> pieces;
    oska::NifFile still; // what does not move
    f32 seconds = 0, col_t = 0;
    std::string sound;   // editor id
};
constexpr f32 kPieceHz = 15;

// The triangles of g whose vertices `of` gives to `id`.
oska::NifGeom some_of(const oska::NifGeom &g, const std::vector<u16> &of, u16 id) {
    oska::NifGeom o = g;
    o.pos.clear(), o.nrm.clear(), o.tan.clear(), o.bitan.clear(), o.uv.clear(), o.col.clear(), o.tris.clear();
    o.skinned = false, o.skin = oska::NifSkin(), o.moving.clear();
    const size_t nv = g.pos.size() / 3;
    std::vector<u32> map(nv, 0xFFFFFFFFu);
    auto copy = [&](const std::vector<f32> &from, std::vector<f32> &to, size_t v, size_t n) {
        if (from.size() >= nv * n) to.insert(to.end(), from.begin() + (long)(v * n), from.begin() + (long)((v + 1) * n));
    };
    for (size_t t = 0; t + 2 < g.tris.size(); t += 3) {
        if (of[g.tris[t]] != id) continue;
        for (int k = 0; k < 3; k++) {
            const u32 v = g.tris[t + (size_t)k];
            if (map[v] == 0xFFFFFFFFu) {
                map[v] = (u32)(o.pos.size() / 3);
                copy(g.pos, o.pos, v, 3), copy(g.nrm, o.nrm, v, 3), copy(g.tan, o.tan, v, 3), copy(g.bitan, o.bitan, v, 3);
                copy(g.uv, o.uv, v, 2), copy(g.col, o.col, v, 4);
            }
            o.tris.push_back(map[v]);
        }
    }
    return o;
}
bool set_piece(const std::vector<u8> &nd, const oska::NifFile &nif, SetPiece &sp, std::string &why) {
    const File f{nd, nif};
    Sequence a, b, c;
    std::string skip;
    if (!f.sequence("AnimIdle01", a, skip) || !f.sequence("AnimTrans01", b, skip) || !f.sequence("AnimIdle02", c, skip)) return false;
    if (Sequence d; f.sequence("AnimIdle03", d, skip)) return false; // (it goes on from there, or back: the light of Meridia's statue)
    oska::NifParseOptions po;
    po.skinned = po.collision = po.node_worlds = true;
    oska::NifFile at;
    std::string err;
    // where its nodes are at rest
    if (!oska::nif_parse(nd.data(), nd.size(), po, at, err)) return false;
    const auto rest = at.node_local;
    sp.before = pose_at(a, a.start, rest), sp.after = pose_at(c, c.start, rest);
    sp.shown_before = a.shown_at(a.start), sp.shown_after = c.shown_at(c.start);
    sp.seconds = b.stop - b.start;
    if (sp.seconds <= 0) return false;
    for (const auto &t : b.text)
        if (sp.sound.empty() && !strncasecmp(t.second.c_str(), "SoundPlay.", 10)) sp.sound = t.second.substr(10);
    // the shapes as the fall begins, whatever is shown then
    std::set<std::string> names;
    for (const auto &n : b.nodes) names.insert(n.first);
    for (const auto &n : b.shown) names.insert(n.first);
    const auto begin = pose_at(b, b.start, rest);
    std::map<std::string, bool> all;
    for (const auto &n : b.shown) all[n.first] = true;
    po.node_local = &begin, po.moving = &names, po.shown = &all;
    at = oska::NifFile();
    if (!oska::nif_parse(nd.data(), nd.size(), po, at, err)) return false;
    const u32 keys = std::max(2u, (u32)std::lround(sp.seconds * kPieceHz) + 1);
    std::vector<std::map<std::string, std::array<f32, 12>>> world(keys); // of each node at each key
    for (u32 k = 0; k < keys; k++) {
        const auto pose = pose_at(b, b.start + sp.seconds * (f32)k / (f32)(keys - 1), rest);
        po.node_local = &pose;
        oska::NifFile n;
        if (!oska::nif_parse(nd.data(), nd.size(), po, n, err)) return false;
        world[k] = std::move(n.node_world_by_name);
    }
    std::map<std::string, std::vector<oska::NifGeom>> of; // by the node that carries them
    for (oska::NifGeom &g : at.geoms) {
        if (oska::classify_shape(g) != oska::ShapeClass::Render) continue;
        if (!g.skinned) {
            of[g.moving].push_back(g);
            continue;
        }
        const size_t nv = g.pos.size() / 3;
        std::vector<u16> bone(nv, 0);
        const oska::NifSkin sk = g.skin;
        oska::bake_skin(g, true);
        for (size_t v = 0; v < nv && v < sk.vertex_weights.size(); v++) {
            f32 most = 0;
            for (const auto &w : sk.vertex_weights[v])
                if (w.second > most) most = w.second, bone[v] = w.first;
        }
        for (size_t t = 0; t + 2 < g.tris.size(); t += 3)
            if (bone[g.tris[t]] != bone[g.tris[t + 1]] || bone[g.tris[t]] != bone[g.tris[t + 2]]) { why = "a skin that bends"; return false; }
        for (u16 i = 0; i < sk.bone_names.size(); i++) {
            oska::NifGeom p = some_of(g, bone, i);
            if (!p.tris.empty()) of[sk.bone_names[i]].push_back(std::move(p));
        }
    }
    sp.still = at;
    sp.still.geoms.clear();
    bool moves = false;
    for (auto &o : of) {
        if (o.first.empty()) { sp.still.geoms = std::move(o.second); continue; }
        bool solid = false; // only flames and glows: no set piece for their sake
        for (const oska::NifGeom &g : o.second) solid |= g.mat.kind == oska::NifMaterial::LIGHTING;
        Piece p;
        p.nif = at;
        p.nif.geoms = std::move(o.second);
        for (oska::NifGeom &g : p.nif.geoms) g.moving.clear();
        bound(p.nif, p.sphere);
        if (const auto v = b.shown.find(o.first); v != b.shown.end()) {
            f32 on = 2, off = 1;
            for (const auto &k : v->second) {
                const f32 t = (k.first - b.start) / sp.seconds;
                if (k.second && on > 1) on = t;
                if (!k.second && on <= 1 && off >= 1) off = t;
            }
            p.on = on, p.off = off;
            moves |= solid && (on > 0 || off < 1);
            if (on > 1) continue; // never seen
        }
        const auto w0 = world[0].find(o.first);
        const M back = w0 != world[0].end() ? inverse(wide(w0->second)) : M{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
        for (u32 k = 0; k < keys; k++) {
            M rel = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
            if (const auto w = world[k].find(o.first); w0 != world[0].end() && w != world[k].end()) rel = mul(wide(w->second), back);
            std::array<f32, 7> key;
            double q[4];
            get_quat(rel, q);
            f32 d = 0;
            for (size_t i = 0; i < 3; i++) {
                key[i] = (f32)(rel[i * 4] * p.sphere[0] + rel[i * 4 + 1] * p.sphere[1] + rel[i * 4 + 2] * p.sphere[2] + rel[i * 4 + 3]);
                d += std::fabs(key[i] - p.sphere[i]);
            }
            for (size_t i = 0; i < 4; i++) key[3 + i] = (f32)q[i];
            moves |= solid && (d > 1 || std::fabs(q[3]) < 0.999);
            p.keys.push_back(key);
        }
        sp.pieces.push_back(std::move(p));
    }
    // what one bumps into changes when the body that goes furthest is halfway
    f32 most = 1;
    for (const oska::NifCollisionRef &col : at.collisions) {
        if (col.moving.empty() || !world[0].count(col.owner_name)) continue;
        auto way = [&](u32 k) {
            f32 d = 0;
            for (size_t i = 3; i < 12; i += 4) d += std::fabs(world[k][col.owner_name][i] - world[0][col.owner_name][i]);
            return d;
        };
        const f32 all_of_it = way(keys - 1);
        if (all_of_it <= most) continue;
        most = all_of_it;
        u32 k = 0;
        while (k < keys - 1 && way(k) < all_of_it / 2) k++;
        sp.col_t = (f32)k / (f32)(keys - 1);
    }
    return moves && !sp.pieces.empty();
}

} // namespace

int main(int argc, char **argv) {
    std::string data = oska::default_skyrim_data_dir(), out, plugins = "Skyrim.esm,Update.esm", variants_file, textures_file;
    std::set<std::string> textures;
    oska::g_mesh_textures = &textures;
    bool verbose = false;
    for (int i = 1; i < argc; i++) {
        const std::string a = argv[i];
        if (a == "-v") verbose = true;
        else if (a == "--out" && i + 1 < argc) out = argv[++i];
        else if (a == "--data" && i + 1 < argc) data = argv[++i];
        else if (a == "--plugins" && i + 1 < argc) plugins = argv[++i];
        else if (a == "--variants" && i + 1 < argc) variants_file = argv[++i];
        else if (a == "--textures-needed" && i + 1 < argc) textures_file = argv[++i];
        else { std::fprintf(stderr, "usage: osk-doors --out doors.osk [--data DIR] [--plugins a,b] [--variants mesh_variants.txt] [--textures-needed list.txt] [-v]\n"); return 2; }
    }
    if (out.empty()) { std::fprintf(stderr, "--out?\n"); return 2; }
    std::string err;
    oskv::Variants variants;
    if (!variants_file.empty() && !variants.load(variants_file)) { std::fprintf(stderr, "cannot read %s\n", variants_file.c_str()); return 1; }
    esm::LoadOrder lo;
    plugins = osk::esm::resolve_plugins_or_die(data, plugins);  // auto / @plugins.txt / masters first
    for (size_t p = 0; p < plugins.size();) {
        const size_t c = std::min(plugins.find(',', p), plugins.size());
        if (!lo.add_file(data + "/" + plugins.substr(p, c - p), &err)) { std::fprintf(stderr, "error: %s\n", err.c_str()); return 1; }
        p = c + 1;
    }
    if (!lo.build(&err)) { std::fprintf(stderr, "error: %s\n", err.c_str()); return 1; }
    oska::BsaSet bsa;
    if (!bsa.open_data_dir(data, {"Meshes", "Animations"}, &err)) { std::fprintf(stderr, "error: %s\n", err.c_str()); return 1; }

    PakWriter w;
    if (!w.open(out, 0x524F4F44u)) { std::fprintf(stderr, "cannot write %s\n", out.c_str()); return 1; }
    Table anim{tag("DRAN"), sizeof(OskRecDoorAnim), {}, {}}, open{tag("DROP"), 4, {}, {}}, automatic{tag("DAUT"), 4, {}, {}}, piece{tag("DPCE"), sizeof(OskRecPieces), {}, {}};
    std::map<std::string, OskRecPieces> set_pieces;
    std::map<std::string, std::pair<bool, OskRecDoorAnim>> models;
    std::set<u32> doors;
    u32 bad = 0, still = 0;
    RecordData d;
    auto form = [&](const Record &r, u32 local) { return local ? lo.resolve(r.plugin, local) : 0; };
    auto form_of = [&](const Record &r, const char (&t)[5]) -> u32 {
        const Subrecord *s = d.find(tag(t));
        return s && s->size >= 4 ? form(r, rd32(s->data)) : 0;
    };
    std::map<std::string, u32> sounds;
    for (const Record &r : lo.records())
        if (r.type == tag("SNDR") && lo.winner(r.form_id) == &r && !r.deleted() && lo.read(r, d)) sounds[std::string(d.zstring(tag("EDID")))] = r.form_id;
    for (const Record &r : lo.records()) {
        const bool mstt = r.type == tag("MSTT"), act = r.type == tag("FURN") || r.type == tag("ACTI") || mstt;
        if ((r.type != tag("DOOR") && !act) || lo.winner(r.form_id) != &r || r.deleted() || !lo.read(r, d)) continue;
        std::string model = esm::normalize_asset_path(std::string(d.zstring(tag("MODL"))), "meshes/"), path = model;
        const bool wall = act && model.find("wallcollapse") != std::string::npos; // a dragon comes through it: its Havok "Open" animation
        if (model.empty()) continue;
        if (!act) doors.insert(r.form_id);
        if (const Subrecord *s = act ? nullptr : d.find(tag("FNAM")); s && s->size && s->data[0] & 2) { // walked into, it is gone through
            const u32 one = 1;
            automatic.rows[r.form_id].assign((const u8 *)&one, (const u8 *)&one + 4);
        }
        const auto v = variants.by_base.find(r.form_id);
        if (v != variants.by_base.end()) path = v->second;
        auto it = models.find(path);
        if (it == models.end()) [&] { // the first base with this model: convert it
            it = models.emplace(path, std::make_pair(false, OskRecDoorAnim{})).first;
            OskRecDoorAnim &x = it->second.second;
            std::vector<u8> nd;
            oska::NifFile nif;
            oska::NifParseOptions po;
            po.collision = true;
            if (!bsa.find(model) || !bsa.extract(model, nd, &err) || !oska::nif_parse(nd.data(), nd.size(), po, nif, err)) { bad++; std::printf("bad %s\n", model.c_str()); return; }
            Sequence op, cl;
            std::string why;
            File f{nd, nif};
            if (SetPiece sp; act && set_piece(nd, nif, sp, why)) {
                OskRecPieces pc{};
                oska::MeshOptions mo;
                auto add = [&](const std::string &name, const oska::MeshResult &res, u32 key[2]) {
                    const u64 k = osk_path_key(name.c_str());
                    if (const std::string e = oska::validate_oskm(res.payload.data(), res.payload.size()); !e.empty()) { std::printf("%s: %s\n", name.c_str(), e.c_str()); return; }
                    w.add(k, OSK_ASSET_MESH, res.payload.data(), res.payload.size(), name);
                    key[0] = (u32)k, key[1] = (u32)(k >> 32);
                };
                // the two states, whole
                auto state = [&](const char *name, const std::map<std::string, std::array<f32, 12>> &pose, const std::map<std::string, bool> &shown, u32 key[2], f32 sphere[4]) {
                    oska::MeshResult res;
                    oska::MeshOptions so;
                    so.pose = pose, so.shown = shown, so.skinned_node_pose = true;
                    if (!oska::convert_nif(nd.data(), nd.size(), model, so, res, err)) { std::printf("%s%s: %s\n", path.c_str(), name, err.c_str()); return; }
                    add(path + name, res, key);
                    const OskMeshHeader *h = (const OskMeshHeader *)res.payload.data();
                    std::memcpy(sphere, h->sphere, 16);
                };
                state("#before", sp.before, sp.shown_before, pc.before, pc.before_sphere);
                state("#after", sp.after, sp.shown_after, pc.after, pc.after_sphere);
                if (!sp.still.geoms.empty()) {
                    oska::MeshResult res;
                    if (oska::build_mesh(sp.still, model, mo, res, err)) add(path + "#during", res, pc.during), bound(sp.still, pc.during_sphere);
                }
                { // the end state's collision
                    oska::NifParseOptions co;
                    co.collision = true, co.node_local = &sp.after;
                    oska::NifFile n;
                    oska::ColSoup soup;
                    oska::ColStats st;
                    std::vector<u8> col;
                    const u64 k = osk_path_key((path + "#after").c_str());
                    if (oska::nif_parse(nd.data(), nd.size(), co, n, err) && oska::extract_collision(n, nd.data(), nd.size(), oska::ColOptions(), soup, st, err) &&
                        oska::build_collision_payload(soup, col, st, err) && !col.empty())
                        w.add(oska::collision_key(k), OSK_ASSET_COLLISION, col.data(), col.size(), path + "#after");
                    x.frame[0] = (u32)k, x.frame[1] = (u32)(k >> 32);
                    x.frame_sphere[3] = -1;
                }
                pc.keys = (u32)sp.pieces[0].keys.size();
                pc.first = (u32)piece.lists.size();
                pc.col_t = sp.col_t;
                std::vector<OskRecPiece> rows;
                std::vector<s16> keys;
                for (const Piece &p : sp.pieces) {
                    oska::MeshResult res;
                    OskRecPiece q{};
                    if (!oska::build_mesh(p.nif, model, mo, res, err)) { std::printf("%s: %s\n", path.c_str(), err.c_str()); continue; }
                    add(path + "#p" + std::to_string(rows.size()), res, q.mesh);
                    std::memcpy(q.sphere, p.sphere, sizeof q.sphere);
                    q.on = p.on, q.off = p.off;
                    rows.push_back(q);
                    for (const auto &k : p.keys) {
                        for (size_t i = 0; i < 3; i++) keys.push_back((s16)std::lround(std::clamp(k[i] * 16.f, -32767.f, 32767.f)));
                        keys.push_back(0);
                        for (size_t i = 3; i < 7; i++) keys.push_back((s16)std::lround(k[i] * 32767.f));
                    }
                }
                pc.count = (u32)rows.size();
                for (size_t i = 0; i < rows.size() * 8; i++) piece.lists.push_back(rd32((const u8 *)rows.data() + i * 4));
                for (size_t i = 0; i < keys.size() / 2; i++) piece.lists.push_back(rd32((const u8 *)keys.data() + i * 4));
                x.flags = OSK_DOORF_PIECES;
                x.open_s = sp.seconds, x.close_s = 0;
                if (const auto s = sounds.find(sp.sound); s != sounds.end()) x.open_sound = s->second;
                it->second.first = true;
                set_pieces[path] = pc;
                std::printf("%-70s falls: %u pieces x %u keys, %.2f s, collision at %.2f, sound %08x\n", path.c_str(), pc.count, pc.keys, sp.seconds, sp.col_t, x.open_sound);
                return;
            }
            if (mstt) { still++; return; }
            std::string dir;
            for (size_t k = 0; act && k < nif.blocks.type_of.size(); k++)
                if (nif.blocks.type((s32)k) == "BSBehaviorGraphExtraData" && nif.blocks.sizes[k] >= 8)
                    dir = esm::normalize_asset_path(f.str(rd32(f.block((s32)k) + 4)), "meshes/");
            const bool havok = !dir.empty() && havok_sequence(bsa, dir.substr(0, dir.rfind('/') + 1), wall ? 1.5f : 60.f, op, why);
            if (!havok && !f.sequence("Open", op, why)) { still++; if (verbose) std::printf("still %s\n", model.c_str()); return; }
            x.open_s = op.stop - op.start;
            x.close_s = f.sequence("Close", cl, why) ? cl.stop - cl.start : x.open_s;
            if (const f32 c = havok && !wall ? havok_seconds(bsa, dir.substr(0, dir.rfind('/') + 1), "close") : 0.f; c > 0) x.close_s = c; // a bear trap snaps shut quicker than it is set
            why.clear();
            // where a node stands in its parent at time t of the opening (op), as it stands in the file when nothing moves it
            // (a shape the opening moves by name, a lexicon stand's gears, is no node: where it stands is the shape's own)
            auto rest_of = [&](const std::string &node) {
                if (const auto nl = nif.node_local.find(node); nl != nif.node_local.end()) return wide(nl->second);
                if (const auto mv = nif.moving.find(node); mv != nif.moving.end()) return wide(mv->second.local);
                return M{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
            };
            auto local_at = [&](const std::string &node, f32 t, M &l) {
                l = rest_of(node);
                const auto tr = op.nodes.find(node);
                if (tr == op.nodes.end()) return false;
                const M rest = l;
                const double s = std::sqrt(rest[0] * rest[0] + rest[4] * rest[4] + rest[8] * rest[8]);
                tr->second.at(op.start + t, l);
                if (std::fabs(s - 1) > 1e-3)
                    for (int i = 0; i < 12; i++) l[i] *= i % 4 == 3 ? 1 : s / std::sqrt(l[0] * l[0] + l[4] * l[4] + l[8] * l[8]);
                return true;
            };
            // what the opening moves: not a node whose keys keep it where it stands (a trap's frame, under which its jaws
            // and hinges move each their own way)
            std::set<std::string> names;
            for (auto &n : op.nodes) {
                f32 most = 0;
                for (int k = 0; k < OSK_DOOR_KEYS; k++) {
                    M l;
                    local_at(n.first, x.open_s * (f32)k / (OSK_DOOR_KEYS - 1), l);
                    const M rest = rest_of(n.first);
                    for (int i = 0; i < 12; i++) most = std::max(most, (f32)std::fabs(l[i] - rest[i]) * (i % 4 == 3 ? 1.f : 100.f));
                }
                if (most > 0.05f || !nif.node_local.count(n.first)) names.insert(n.first);
            }
            if (names.empty()) for (auto &n : op.nodes) names.insert(n.first);
            po.moving = &names;
            po.node_worlds = true;
            po.moving_nearest = true; // each part on its nearest moving node, its keys through the ones above it
            nif = oska::NifFile();
            oska::nif_parse(nd.data(), nd.size(), po, nif, err);
            if (nif.moving.size() > OSK_DOOR_PARTS) { // more than a row holds: the topmost ones, each with all below it
                po.moving_nearest = false;
                nif = oska::NifFile();
                oska::nif_parse(nd.data(), nd.size(), po, nif, err);
            }
            // a node in the model at time t: the moving ones above it at t too
            auto chain_at = [&](const std::string &node, f32 t, bool moved) {
                std::vector<std::string> up;
                bool rooted = false; // up reaches the model's root node
                for (std::string n = node; !n.empty() && up.size() < 64;) {
                    up.push_back(n);
                    const auto p = nif.node_parent_by_name.find(n);
                    if (p != nif.node_parent_by_name.end()) {
                        rooted = p->second.empty();
                        n = p->second;
                        continue;
                    }
                    n.clear();
                    for (const oska::NifGeom &g : nif.geoms)
                        if (g.name == up.back() && !g.parent_name.empty()) { n = g.parent_name; break; }
                }
                M w = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
                if (!rooted) // where it hangs is not known as nodes: its parent as the file has it
                    if (const auto mv = nif.moving.find(up.back()); mv != nif.moving.end()) w = wide(mv->second.parent);
                for (auto it = up.rbegin(); it != up.rend(); ++it) {
                    M l;
                    const bool animated = local_at(*it, t, l);
                    if (!moved || !animated || !names.count(*it)) l = rest_of(*it);
                    if (it == up.rbegin() && rooted && po.ref_root) l = M{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0}; // the reference's place
                    w = mul(w, l);
                }
                return w;
            };
            // a part of its own off where the file has it when the opening begins, where the rest are not (a door's
            // knocker): the parts as they were, the topmost ones, rather than none
            if (po.moving_nearest && act) {
                bool off = false, back = true;
                for (auto &m : nif.moving) {
                    const M b = inverse(chain_at(m.first, 0, false));
                    for (int k = 0; k < OSK_DOOR_KEYS; k += OSK_DOOR_KEYS - 1) {
                        const M rel = mul(chain_at(m.first, x.open_s * (f32)k / (OSK_DOOR_KEYS - 1), true), b);
                        double q[4];
                        get_quat(rel, q);
                        const double d = 2 * std::acos(std::min(1.0, std::fabs(q[3]))) * 57.29578 + std::sqrt(rel[3] * rel[3] + rel[7] * rel[7] + rel[11] * rel[11]);
                        if (!k) off |= d > 2;
                        else back &= d <= 2;
                    }
                }
                if (off && !back) {
                    po.moving_nearest = false;
                    nif = oska::NifFile();
                    oska::nif_parse(nd.data(), nd.size(), po, nif, err);
                }
            }
            if (v != variants.by_base.end()) oska::apply_variant(nif, variants.by_path[path]);
            oska::MeshOptions mo;
            bool shifted = false, ends_at_rest = true; // where the opening begins / ends against the model as it is
            auto emit = [&](const std::string &node, const std::string &name, u32 key[2], f32 sphere[4]) {
                oska::NifFile part = nif;
                part.geoms.clear();
                for (const oska::NifGeom &g : nif.geoms)
                    if (g.moving == node && oska::classify_shape(g) == oska::ShapeClass::Render) part.geoms.push_back(g);
                if (part.geoms.empty()) return false;
                oska::MeshResult res;
                if (!oska::build_mesh(part, model, mo, res, err)) { std::printf("%s: %s\n", name.c_str(), err.c_str()); return false; }
                if (const std::string e = oska::validate_oskm(res.payload.data(), res.payload.size()); !e.empty()) { std::printf("%s: %s\n", name.c_str(), e.c_str()); return false; }
                const u64 k = osk_path_key(name.c_str());
                w.add(k, OSK_ASSET_MESH, res.payload.data(), res.payload.size(), name);
                key[0] = (u32)k, key[1] = (u32)(k >> 32);
                bound(part, sphere);
                return true;
            };
            std::vector<std::string> part_node;
            for (auto &m : nif.moving) {
                if (x.parts == OSK_DOOR_PARTS) { why = "too many parts (" + std::to_string(nif.moving.size()) + ")"; break; }
                OskRecDoorPart &p = x.part[x.parts];
                if (!emit(m.first, path + "#" + std::to_string(x.parts), p.mesh, p.sphere)) continue;
                p.keys = (u32)anim.lists.size();
                const M back = inverse(chain_at(m.first, 0, false)); // the part as the file has it
                double turn = 0, off = 0;
                for (int k = 0; k < OSK_DOOR_KEYS; k++) {
                    const M rel = mul(chain_at(m.first, x.open_s * (f32)k / (OSK_DOOR_KEYS - 1), true), back);
                    double q[4];
                    get_quat(rel, q);
                    const f32 v7[7] = {(f32)rel[3], (f32)rel[7], (f32)rel[11], (f32)q[0], (f32)q[1], (f32)q[2], (f32)q[3]};
                    for (f32 c : v7) anim.lists.push_back(rd32((const u8 *)&c));
                    const double ang = 2 * std::acos(std::min(1.0, std::fabs(q[3]))) * 57.29578;
                    const double mv = std::sqrt(rel[3] * rel[3] + rel[7] * rel[7] + rel[11] * rel[11]);
                    if (!k) off = ang + mv, shifted |= off > 2;
                    if (k == OSK_DOOR_KEYS - 1) ends_at_rest &= ang + mv <= 2;
                    turn = std::max(turn, ang);
                }
                part_node.push_back(m.first);
                x.parts++;
                if (verbose || off > 1) std::printf("%-70s %-22s turns %5.1f%s\n", path.c_str(), m.first.c_str(), turn, off > 1 ? "  NOT AT REST WHEN SHUT" : "");
            }
            // what moves is in the way where it stands: its collision, in the model's space as the mesh is
            auto emit_collision = [&](const std::string &node, const std::string &name) {
                oska::NifFile part = nif;
                part.collisions.erase(std::remove_if(part.collisions.begin(), part.collisions.end(), [&](const oska::NifCollisionRef &c) { return c.moving != node; }), part.collisions.end());
                oska::ColSoup soup;
                oska::ColStats st;
                std::vector<u8> col;
                if (oska::extract_collision(part, nd.data(), nd.size(), oska::ColOptions(), soup, st, err) && oska::build_collision_payload(soup, col, st, err) && !col.empty())
                    w.add(oska::collision_key(osk_path_key(name.c_str())), OSK_ASSET_COLLISION, col.data(), col.size(), name);
            };
            if (act && shifted && ends_at_rest && x.parts) { // the model has it open (a bridge down): the keys backwards
                x.flags = OSK_DOORF_REVERSED;
                for (u32 p = 0; p < x.parts; p++) {
                    u32 *key = &anim.lists[x.part[p].keys];
                    for (int k = 0; k < OSK_DOOR_KEYS / 2; k++) std::swap_ranges(key + k * 7, key + k * 7 + 7, key + (OSK_DOOR_KEYS - 1 - k) * 7);
                    emit_collision(part_node[p], path + "#" + std::to_string(p));
                }
                if (verbose) std::printf("%-70s rests open: kept backwards\n", path.c_str());
            } else if (act && shifted) x.parts = 0; // it starts the game elsewhere than its model has it: left as it is
            if (!why.empty()) std::printf("%s: %s\n", path.c_str(), why.c_str());
            const std::string frame = path + "#f";
            emit("", frame, x.frame, x.frame_sphere);
            emit_collision("", frame);
            const u64 fk = osk_path_key(frame.c_str());
            x.frame[0] = (u32)fk, x.frame[1] = (u32)(fk >> 32);
            if (x.frame_sphere[3] <= 0) x.frame_sphere[3] = -1; // nothing to draw
            it->second.first = x.parts > 0;
        }();
        if (!it->second.first) continue;
        OskRecDoorAnim x = it->second.second;
        const u32 own = x.flags; // the model's: REVERSED, PIECES
        if (own & OSK_DOORF_PIECES) piece.rows[r.form_id].assign((const u8 *)&set_pieces[path], (const u8 *)&set_pieces[path] + sizeof(OskRecPieces));
        if (const Subrecord *s = d.find(tag("FNAM")); s && s->size) x.flags = s->data[0] & 31; // (32, "not opened by who searches", is a wall of ours: 23 prison cells stayed shut)
        if (act) x.flags = OSK_DOORF_HIDDEN | (wall ? OSK_DOORF_WALL : OSK_DOORF_SCRIPTED) | own; // nobody's to open
        if (!act) x.open_sound = form_of(r, "SNAM"), x.close_sound = form_of(r, "ANAM");
        anim.rows[r.form_id].assign((const u8 *)&x, (const u8 *)&x + sizeof x);
    }
    Table pull{tag("DXAP"), sizeof(OskRecList), {}, {}};
    std::map<u32, std::vector<u32>> kids;
    std::map<u32, bool> scripted;
    for (const Record &r : lo.records()) {
        if (r.type != tag("REFR") || lo.winner(r.form_id) != &r || r.deleted() || !lo.read(r, d) || !d.find(tag("XAPR"))) continue;
        const u32 base = form_of(r, "NAME");
        if (!anim.rows.count(base) || d.find(tag("VMAD")) || d.find(tag("XTEL"))) continue;
        std::vector<std::pair<u32, u32>> parents;
        for (const Subrecord &s : d.subs())
            if (s.type == tag("XAPR") && s.size >= 4) parents.emplace_back(form(r, rd32(s.data)), s.size >= 8 ? rd32(s.data + 4) : 0u);
        if (!scripted.count(base)) {
            const Record *b = lo.winner(base);
            scripted[base] = b && lo.read(*b, d) && d.find(tag("VMAD"));
        }
        if (scripted[base]) continue; // records.osk has it
        for (auto &p : parents)
            if (p.first && p.first != r.form_id) kids[p.first].insert(kids[p.first].end(), {r.form_id, base, p.second});
    }
    for (auto &k : kids) {
        const OskRecList l{(u32)pull.lists.size() / 3, (u32)k.second.size() / 3};
        pull.lists.insert(pull.lists.end(), k.second.begin(), k.second.end());
        pull.rows[k.first].assign((const u8 *)&l, (const u8 *)&l + sizeof l);
    }
    for (const Record &r : lo.records()) {
        if (r.type != tag("REFR") || lo.winner(r.form_id) != &r || r.deleted() || !lo.read(r, d) || !d.find(tag("ONAM"))) continue;
        const u32 base = form_of(r, "NAME"), one = 1;
        if (doors.count(base)) open.rows[r.form_id].assign((const u8 *)&one, (const u8 *)&one + 4);
    }
    // the invisible walls: CollisionMarker boxes of a layer the character controller runs into
    Table wall{tag("DWAL"), 4, {}, {}};
    std::map<u32, bool> layer_stops;
    for (const Record &r : lo.records()) {
        if (r.type != tag("COLL") || lo.winner(r.form_id) != &r || r.deleted() || !lo.read(r, d)) continue;
        const Subrecord *b = d.find(tag("BNAM"));
        if (!b || b->size < 4) continue;
        bool &stops = layer_stops[rd32(b->data)];
        for (const Subrecord &c : d.subs())
            if (c.type == tag("CNAM"))
                for (u32 k = 0; k + 4 <= c.size; k += 4) stops |= form(r, rd32(c.data + k)) == 0x8877Fu; // L_CHARCONTROLLER
    }
    for (const Record &r : lo.records()) {
        if (r.type != tag("REFR") || lo.winner(r.form_id) != &r || r.deleted() || !lo.read(r, d) || form_of(r, "NAME") != 0x21u) continue;
        const Subrecord *prim = d.find(tag("XPRM")), *layer = d.find(tag("XTRI"));
        if (!prim || prim->size < 32 || (rd32(prim->data + 28) != 1 && rd32(prim->data + 28) != 3)) continue;
        const u32 l = layer && layer->size >= 4 ? rd32(layer->data) : 1; // L_STATIC
        if (layer_stops[l]) wall.rows[r.form_id].assign((const u8 *)&l, (const u8 *)&l + 4);
    }
    // what destroyed things turn into: the model of each destruction stage that has one (the meshes are meshes.osk's)
    Table dmdl{tag("DMDL"), sizeof(OskRecList), {}, {}};
    {
        std::map<std::string, std::pair<std::array<f32, 4>, u8>> seen; // model -> bounds, OSK_DMDLF_*
        std::map<u32, std::vector<OskRecDestModel>> by_base;
        u32 missing = 0, solid = 0;
        for (const rec::DestModel &m : rec::destruction_models(lo)) {
            auto it = seen.find(m.model);
            if (it == seen.end()) {
                it = seen.emplace(m.model, std::make_pair(std::array<f32, 4>{0, 0, 0, 0}, (u8)OSK_DMDLF_MISSING)).first;
                std::vector<u8> nd;
                oska::NifFile nif;
                oska::NifParseOptions po;
                po.collision = true;
                if (bsa.find(m.model) && bsa.extract(m.model, nd, &err) && oska::nif_parse(nd.data(), nd.size(), po, nif, err)) {
                    it->second.second = nif.collisions.empty() ? 0 : (u8)OSK_DMDLF_COLLISION;
                    bound(nif, it->second.first.data());
                    if (nif.geoms.empty()) it->second.first = {0, 0, 0, 0};
                    solid += !nif.collisions.empty();
                } else {
                    missing++;
                    std::printf("dmdl: %s not read\n", m.model.c_str());
                }
            }
            OskRecDestModel e{};
            e.stage = (u8)std::min<u32>(m.stage, 255), e.index = m.index, e.flags = m.flags, e.model_flags = it->second.second;
            const u64 k = osk_path_key(m.model.c_str());
            e.mesh[0] = (u32)k, e.mesh[1] = (u32)(k >> 32);
            std::memcpy(e.sphere, it->second.first.data(), sizeof e.sphere);
            e.damage_stage = m.damage_stage;
            by_base[m.base].push_back(e);
        }
        for (auto &b : by_base) {
            const OskRecList l{(u32)dmdl.lists.size() / OSK_DEST_MODEL_U32S, (u32)b.second.size()}; // entries of 8 u32
            for (const OskRecDestModel &e : b.second)
                for (u32 i = 0; i < OSK_DEST_MODEL_U32S; i++) dmdl.lists.push_back(rd32((const u8 *)&e + i * 4));
            dmdl.rows[b.first].assign((const u8 *)&l, (const u8 *)&l + sizeof l);
        }
        std::printf("dmdl: %zu bases, %zu models (%u with collision, %u not read)\n", by_base.size(), seen.size(), solid, missing);
    }
    for (Table *t : {&anim, &piece, &open, &pull, &wall, &automatic, &dmdl}) {
        const std::vector<u8> b = t->bytes();
        w.add(rec::table_key(t->type), OSK_ASSET_RECORDS, b.data(), b.size(), "doors:" + esm::tag_str(t->type));
        std::printf("%s %zu rows %zu bytes\n", esm::tag_str(t->type).c_str(), t->rows.size(), b.size());
    }
    {
        Table lock{tag("LKCL"), sizeof(OskRecList), {}, {}};
        std::map<u32, OskRecList> rows;
        std::string why;
        if (!oska::lock_clips(bsa, rows, lock.lists, why)) std::printf("lock clips: %s\n", why.c_str());
        for (const auto &r : rows) lock.rows[r.first].assign((const u8 *)&r.second, (const u8 *)&r.second + sizeof r.second);
        const std::vector<u8> b = lock.bytes();
        w.add(rec::table_key(lock.type), OSK_ASSET_RECORDS, b.data(), b.size(), "doors:LKCL");
        std::printf("LKCL %zu rows %zu bytes\n", lock.rows.size(), b.size());
    }
    // every named sequence of every placed model (prop_clip_format.h)
    oska::PropClipTables props;
    Table noise{tag("CSND"), 8, {}, {}}; // CONT: its opening and closing sound (SNDR)
    Table pieces{tag("PNOD"), sizeof(OskRecList), {}, {}};
    std::map<std::string, OskRecList> nodes;
    Table havok{tag("PHVC"), sizeof(OskRecList), {}, {}};
    std::map<std::string, std::pair<OskRecList, int>> parts;
    Table graphs{tag("PGRF"), sizeof(OskRecList), {}, {}};
    std::map<std::string, OskRecList> graph, own_graph; // own: the graph of a model whose parts have a sequence for each state
    std::map<std::string, std::map<std::string, std::vector<std::string>>> beside; // project -> clip -> what its graph runs along with it
    auto put_graph = [&](const std::string &project, const std::vector<oska::PropGraphState> &st, u32 start) { // `start`: more flags of the state it starts in
        std::vector<u32> head, tail;
        for (const oska::PropGraphState &q : st) {
            std::string low = q.clip;
            for (char &c : low) c = (char)std::tolower((unsigned char)c);
            beside[project].emplace(low, q.beside);
            OskRecPropState e{props.str(q.clip), q.sound.empty() ? 0 : props.str(q.sound), q.start ? (u32)OSK_PROPS_START | start : 0u,
                              (u32)(st.size() * sizeof(OskRecPropState) / 4 + tail.size()), (u32)q.to.size()};
            for (u32 i = 0; i < sizeof e / 4; i++) head.push_back(rd32((const u8 *)&e + i * 4));
            for (const auto &t : q.to) tail.push_back(props.str(t.first)), tail.push_back(t.second);
            if (verbose) {
                std::printf("graph %s \"%s\"%s %s", project.c_str(), q.clip.c_str(), q.start ? " (start)" : "", q.sound.c_str());
                for (const auto &t : q.to) std::printf("  %s -> %s", t.first.c_str(), st[t.second].clip.c_str());
                std::printf("\n");
            }
        }
        head.insert(head.end(), tail.begin(), tail.end());
        const OskRecList l{(u32)graphs.lists.size(), (u32)head.size()};
        graphs.lists.insert(graphs.lists.end(), head.begin(), head.end());
        return l;
    };
    {
        const auto may_move = [&](const Record &r) {
            return (r.type == tag("DOOR") || r.type == tag("ACTI") || r.type == tag("TACT") || r.type == tag("MSTT") ||
                    r.type == tag("FURN") || r.type == tag("CONT") || r.type == tag("FLOR") || r.type == tag("LIGH") || r.type == tag("STAT")) &&
                   lo.winner(r.form_id) == &r && !r.deleted() && lo.read(r, d);
        };
        // the models' clips, all read beforehand on every core
        struct Read { oska::PropModel model; std::string err; bool there = false, ok = false; };
        std::map<std::string, Read> ahead;
        for (const Record &r : lo.records())
            if (may_move(r)) ahead[esm::normalize_asset_path(std::string(d.zstring(tag("MODL"))), "meshes/")];
        ahead.erase("");
        std::vector<std::pair<const std::string, Read> *> todo;
        for (auto &x : ahead) todo.push_back(&x);
        oska::parallel_for(todo.size(), 0, [&](size_t i) {
            Read &x = todo[i]->second;
            std::vector<u8> nd;
            x.there = bsa.find(todo[i]->first) && bsa.extract(todo[i]->first, nd, &x.err);
            x.ok = x.there && oska::read_prop_model(nd, x.model, x.err);
        });
        std::map<std::string, oska::PropModel> read;
        std::map<std::string, u32> unread, clip_names;
        u32 nclips = 0, nmodels = 0;
        for (const Record &r : lo.records()) {
            if (!may_move(r)) continue;
            if (r.type == tag("CONT"))
                if (const u32 snd[2] = {form_of(r, "SNAM"), form_of(r, "QNAM")}; snd[0] | snd[1]) noise.rows[r.form_id].assign((const u8 *)snd, (const u8 *)snd + 8);
            const std::string model = esm::normalize_asset_path(std::string(d.zstring(tag("MODL"))), "meshes/");
            if (model.empty()) continue;
            auto it = read.find(model);
            if (it == read.end()) {
                Read &x = ahead[model];
                it = read.emplace(model, std::move(x.model)).first;
                if (!x.there) continue;
                if (!x.ok) { if (verbose) std::printf("clips: %s: %s\n", model.c_str(), x.err.c_str()); continue; }
                nmodels += !it->second.empty();
                for (const oska::PropClip &c : it->second.clips) {
                    nclips++;
                    clip_names[c.name]++;
                    if (!c.unread.empty()) unread[c.unread]++;
                    if (verbose) std::printf("clip %s \"%s\" %.2f s cycle %u, %zu nodes, %zu texts\n", model.c_str(), c.name.c_str(), c.seconds, c.cycle, c.nodes.size(), c.texts.size());
                }
            }
            props.add(r.form_id, model, it->second);
            if (!it->second.behavior.empty() && !it->second.clips.empty() && !anim.rows.count(r.form_id)) { // which event of the graph plays which clip
                const std::string &project = it->second.behavior;
                auto g = graph.find(project);
                if (g == graph.end()) {
                    g = graph.emplace(project, OskRecList{0, 0}).first;
                    std::vector<oska::PropGraphState> st;
                    std::string why;
                    if (oska::prop_graph(bsa, project, st, why)) {
                        g->second = put_graph(project, st, 0);
                    }
                    if (!why.empty()) std::printf("graph: %s: %s\n", project.c_str(), why.c_str());
                }
                if (g->second.count) graphs.rows[r.form_id].assign((const u8 *)&g->second, (const u8 *)&g->second + sizeof(OskRecList));
            }
            if (!anim.rows.count(r.form_id) && (r.type == tag("CONT") || r.type == tag("ACTI") || r.type == tag("TACT") || r.type == tag("FURN") || r.type == tag("MSTT") || r.type == tag("STAT") || r.type == tag("FLOR"))) {
                const auto v = variants.by_base.find(r.form_id); // of what a clip moves only a piece
                const std::string path = v != variants.by_base.end() ? v->second : model;
                auto np = nodes.find(path);
                if (np == nodes.end()) {
                    np = nodes.emplace(path, OskRecList{0, 0}).first;
                    std::vector<u8> nd;
                    std::vector<oska::PropNodePart> ps, lit;
                    std::string why, glow;
                    const oskv::Variant *const swaps = v != variants.by_base.end() ? &variants.by_path[path] : nullptr;
                    if (!it->second.clips.empty() && bsa.extract(model, nd, &err)) {
                        if ((r.type == tag("MSTT") && !graphs.rows.count(r.form_id)) || r.type == tag("STAT") || r.type == tag("FLOR") || !oska::prop_nodes(path, model, nd, it->second, r.type == tag("CONT"), !it->second.behavior.empty() && r.type != tag("MSTT"), swaps, w, ps, why)) ps.clear();
                        if (oska::prop_glows(path, model, nd, it->second, ps, beside[it->second.behavior], oska::placed_clips(bsa, model, nd), swaps, w, lit, glow)) ps.insert(ps.begin(), lit.begin(), lit.end());
                        if (!glow.empty()) std::printf("glows: %s: %s\n", path.c_str(), glow.c_str());
                    }
                    if (!ps.empty()) {
                        np->second = OskRecList{(u32)pieces.lists.size() / OSK_PROP_PART_U32S, (u32)ps.size()};
                        for (const oska::PropNodePart &q : ps) {
                            OskRecPropPart e{};
                            std::memcpy(e.mesh, q.mesh, sizeof e.mesh), std::memcpy(e.sphere, q.sphere, sizeof e.sphere);
                            e.name = q.node.empty() ? 0 : props.str(q.node);
                            e.clip = q.clip.empty() ? 0 : props.str(q.clip);
                            for (u32 i = 0; i < OSK_PROP_PART_U32S; i++) pieces.lists.push_back(rd32((const u8 *)&e + i * 4));
                        }
                    }
                    if (!why.empty()) std::printf("nodes: %s: %s\n", path.c_str(), why.c_str());
                }
                if (np->second.count) pieces.rows[r.form_id].assign((const u8 *)&np->second, (const u8 *)&np->second + sizeof(OskRecList));
            }
            if (it->second.behavior.empty()) continue;
            auto pp = parts.find(model); // what a Havok graph moves only a piece of
            if (pp == parts.end()) {
                pp = parts.emplace(model, std::make_pair(OskRecList{0, 0}, 0)).first;
                oska::PropParts o;
                std::vector<u8> nd;
                if (oska::prop_parts(bsa, model, it->second.behavior, w, o) ||
                    (o.report.empty() && r.type == tag("ACTI") && !it->second.clips.empty() && bsa.extract(model, nd, &err) && oska::prop_bends(model, model, nd, w, o))) {
                    if (!o.graph.empty()) own_graph[model] = put_graph(it->second.behavior, o.graph, OSK_PROPS_PLAYS);
                    pp->second.first = OskRecList{(u32)havok.lists.size(), (u32)(o.ospa.size() / 4)};
                    for (size_t i = 0; i < o.ospa.size(); i += 4) havok.lists.push_back(rd32(&o.ospa[i]));
                }
                if (!o.report.empty()) std::printf("parts: %s: %s\n", model.c_str(), o.report.c_str());
            }
            if (const auto g = own_graph.find(model); g != own_graph.end()) {
                if (r.type == tag("DOOR")) continue; // (what opens and closes it is in 'DRAN')
                anim.rows.erase(r.form_id), open.rows.erase(r.form_id), automatic.rows.erase(r.form_id), piece.rows.erase(r.form_id); // (its "Open" is in that graph)
                graphs.rows[r.form_id].assign((const u8 *)&g->second, (const u8 *)&g->second + sizeof(OskRecList));
            }
            if (pp->second.first.count) havok.rows[r.form_id].assign((const u8 *)&pp->second.first, (const u8 *)&pp->second.first + sizeof(OskRecList));
        }
        std::printf("clips: %u in %u models\n", nclips, nmodels);
        for (const auto &u : unread) std::printf("clips: %u with a node moved by a %s (left out)\n", u.second, u.first.c_str());
        const std::vector<u8> cb = props.clips(), sb = props.strings();
        const std::vector<u8> cs = noise.bytes();
        w.add(rec::table_key(tag("CSND")), OSK_ASSET_RECORDS, cs.data(), cs.size(), "doors:CSND");
        std::printf("CSND %zu rows %zu bytes\n", noise.rows.size(), cs.size());
        const std::vector<u8> nb = pieces.bytes();
        w.add(rec::table_key(tag("PNOD")), OSK_ASSET_RECORDS, nb.data(), nb.size(), "doors:PNOD");
        std::printf("PNOD %zu rows %zu bytes\n", pieces.rows.size(), nb.size());
        const std::vector<u8> gb = graphs.bytes();
        w.add(rec::table_key(tag("PGRF")), OSK_ASSET_RECORDS, gb.data(), gb.size(), "doors:PGRF");
        std::printf("PGRF %zu rows of %zu graphs %zu bytes\n", graphs.rows.size(), graph.size(), gb.size());
        const std::vector<u8> hb = havok.bytes();
        w.add(rec::table_key(tag("PHVC")), OSK_ASSET_RECORDS, hb.data(), hb.size(), "doors:PHVC");
        std::printf("PHVC %zu rows %zu bytes\n", havok.rows.size(), hb.size());
        w.add(rec::table_key(tag("PCLP")), OSK_ASSET_RECORDS, cb.data(), cb.size(), "doors:PCLP");
        w.add(rec::table_key(tag("PCLS")), OSK_ASSET_RECORDS, sb.data(), sb.size(), "doors:PCLS");
        std::printf("PCLP %zu rows %zu bytes\nPCLS %zu bytes\n", props.models(), cb.size(), sb.size());
    }
    std::printf("%zu models, %u without an Open sequence, %u not read\n", models.size(), still, bad);
    if (!w.finish()) { std::fprintf(stderr, "pak write failed\n"); return 1; }
    if (!textures_file.empty()) { /* what only a moving or glowing piece wears: for the texture converter */
        FILE *f = std::fopen(textures_file.c_str(), "wb");
        if (!f) { std::fprintf(stderr, "cannot write %s\n", textures_file.c_str()); return 1; }
        for (const std::string &t : textures) std::fprintf(f, "%s\n", t.c_str());
        std::fclose(f);
        std::printf("%zu textures\n", textures.size());
    }
    return 0;
}
