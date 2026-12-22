#include "nif.h"

#include "util.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <strings.h>
#include <set>

/* T-INTROVIS: vanilla meshes carry placeholder texture slots "\x08ERR" / "\x08NOR" (blacksmithforge01, ferngrass01,
 * tundragrass01, waterkelp ...): not paths. Kept, they became the keys of "textures/err" / "textures/nor", which no pak
 * has ("not found in any pak" every load). A slot string with a control character is treated as empty. */
static std::string tex_clean(const std::string &s) {
    for (unsigned char c : s)
        if (c < 0x20) return std::string();
    return s;
}

namespace oska {

namespace {

// Row-major 3x4 affine transform acting on column vectors: p' = R*p + t (R includes scale).
struct Xf {
    f32 m[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    static Xf mul(const Xf &a, const Xf &b) {
        Xf r;
        for (int i = 0; i < 3; i++) {
            for (int j = 0; j < 3; j++)
                r.m[i * 4 + j] = a.m[i * 4 + 0] * b.m[0 * 4 + j] + a.m[i * 4 + 1] * b.m[1 * 4 + j] + a.m[i * 4 + 2] * b.m[2 * 4 + j];
            r.m[i * 4 + 3] = a.m[i * 4 + 0] * b.m[3] + a.m[i * 4 + 1] * b.m[7] + a.m[i * 4 + 2] * b.m[11] + a.m[i * 4 + 3];
        }
        return r;
    }
    void point(const f32 *p, f32 *o) const {
        for (int i = 0; i < 3; i++) o[i] = m[i * 4] * p[0] + m[i * 4 + 1] * p[1] + m[i * 4 + 2] * p[2] + m[i * 4 + 3];
    }
    void dir(const f32 *p, f32 *o) const {  // rotation part, renormalised (uniform scale in NIF)
        for (int i = 0; i < 3; i++) o[i] = m[i * 4] * p[0] + m[i * 4 + 1] * p[1] + m[i * 4 + 2] * p[2];
        f32 l = std::sqrt(o[0] * o[0] + o[1] * o[1] + o[2] * o[2]);
        if (l > 1e-20f) { o[0] /= l; o[1] /= l; o[2] /= l; }
    }
    bool identity() const {
        static const f32 I[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
        return std::memcmp(m, I, sizeof I) == 0;
    }
};

struct AVObject {
    std::string name;
    u32 flags = 0;
    Xf local;
    std::vector<s32> extra;
    s32 collision = -1;
    s32 controller = -1;
};

// Scene-graph context inherited by children.
struct Ctx {
    bool animated = false;   // an ancestor has a controller
    bool editor = false;     // under an "EditorMarker" node
    bool particle = false;   // under NiBSParticleNode / BSMasterParticleSystem
    bool billboard = false;  // under NiBillboardNode
    f32 billboard_xf[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    u16 billboard_mode = 0;  // nif.xml BillboardMode of that node
    s32 billboard_node = -1; // its block index (one camera-facing frame per node)
    bool mps_root = false;   // direct child of root BSMasterParticleSystem
    bool scb_level = false;  // children may be the weapon's scabbard node (root, or a "FadeNode " child chain of it)
    bool scb = false;        // inside the "Scb" subtree
    std::string parent;
    std::string moving;
};

// Skyrim finds a weapon's scabbard (004739e0) among the root's children: the child named exactly "Scb" (case
// insensitive), descending through a child named "FadeNode *". That whole subtree is the scabbard, whatever its
// shapes are called.
bool is_scb_name(const std::string &n) { return !strcasecmp(n.c_str(), "Scb"); }
bool is_fadenode_name(const std::string &n) { return !strncasecmp(n.c_str(), "FadeNode ", 9); }

bool is_editor_marker_name(const std::string &n) {
    static const char kEM[] = "editormarker";
    if (n.size() < sizeof kEM - 1) return false;
    for (size_t i = 0; i + 1 < sizeof kEM; i++)
        if (std::tolower((unsigned char)n[i]) != kEM[i]) return false;
    return true;
}

struct GeomData {
    std::vector<f32> pos, nrm, tan, bitan, uv, col;
    std::vector<u32> tris;
    u32 degenerate = 0;
    bool strips = false;
    f32 bound[4] = {0, 0, 0, 0};
};

class Parser {
public:
    Parser(const u8 *d, size_t n, const NifParseOptions &opt, NifFile &out) : d_(d), n_(n), opt_(opt), out_(out) {}

    void run() {
        header();
        // roots in the footer
        Reader r(d_, n_);
        r.seek(footer_);
        u32 nroots = r.u32_();
        std::vector<s32> roots;
        for (u32 i = 0; i < nroots && i < 4096; i++) roots.push_back(r.s32_());
        out_.blocks.roots = roots;
        collect_emitter_meshes();
        collect_sequences();
        for (s32 root : roots) visit(root, Xf(), 0, false, Ctx());
        if (opt_.skinned) resolve_skin_bones();
        if (opt_.particles) resolve_particles();
    }

private:
    const u8 *d_;
    size_t n_;
    NifParseOptions opt_;
    NifFile &out_;
    std::map<s32, Xf> node_world_;  // world transform of every visited node (skin bone lookup)
    std::vector<std::string> types_;
    std::vector<u16> type_of_;
    std::vector<u32> sizes_;
    std::vector<size_t> offs_;
    std::vector<std::string> strings_;
    size_t footer_ = 0;
    std::set<s32> visiting_;
    s32 unhide_ = -1; /* T-INTROVIS: a hidden-flagged block shown anyway (BSDamageStage stage 0) */
    std::set<s32> emitter_meshes_;  // geometry blocks referenced by NiPSysMeshEmitter
    // T-FXANIM: controller block -> the interpolators NiControllerSequences bind to it (manager-controlled shader
    // and particle controllers carry a NiBlend*Interpolator; the keys live in the sequence) and that sequence's timing.
    struct SeqBind {
        s32 interp = -1;
        s32 vis_interp = -1;
        u32 cycle = 0;
        f32 frequency = 1, start = 0, stop = 0;
        std::string name;
        int prio = 0;
    };
    std::map<s32, std::vector<SeqBind>> seq_binds_;
    bool has_bellows_ = false, has_wait_ = false;
    // A smith's forge (forge.hkx): its behaviour graph rests in "Wait" (glowing coals, a few sparks all the time). The first
    // sequence of the file, "Bellows", plays once while a smith pumps: taken for the rest, its sparks never came again.
    bool forge() const { return has_bellows_ && has_wait_; }

    static int seq_priority(const std::string &lname) {
        if (lname == "idle") return 100;
        if (lname == "mspraylong") return 90;
        if (lname == "mloop") return 85;
        if (lname == "midle") return 80;
        if (lname == "mcastcon") return 70;
        if (lname == "mready") return 65;
        if (lname == "mcast") return 60;
        if (lname == "mcharge") return 55;
        if (lname == "mwardhitabsorb") return 45;
        if (lname == "mbegin") return 40;
        if (lname == "msprayshort") return 35;
        if (lname == "mspraystart") return 30;
        if (lname == "mintro") return 20;
        if (lname == "midlestaff") return 10;
        if (lname == "mend") return 5;
        return 50;
    }

    // Returns max positive float in a NiFloatInterpolator (or -1 if none / not float).
    f32 float_interp_peak(s32 interp) const {
        if (!valid(interp) || type(interp) != "NiFloatInterpolator") return -1.f;
        try {
            Reader r = block(interp);
            f32 val = r.f32_();
            s32 data = r.s32_();
            if (!valid(data) || type(data) != "NiFloatData") return (std::isfinite(val) && val > -1e30f) ? val : -1.f;
            Reader dr = block(data);
            u32 n = dr.u32_();
            if (!n || n > 4096) return (std::isfinite(val) && val > -1e30f) ? val : -1.f;
            u32 kt = dr.u32_();
            u32 stride = kt == 2 ? 4 : (kt == 3 ? 5 : 2);
            f32 best = 0.f;
            for (u32 i = 0; i < n; i++) {
                dr.f32_(); // time
                f32 v = dr.f32_();
                for (u32 s = 2; s < stride; s++) dr.f32_();
                if (std::isfinite(v) && v > best) best = v;
            }
            return best;
        } catch (const std::exception &) {
            return -1.f;
        }
    }

    const SeqBind *pick_seq_bind(s32 c, bool prefer_nonzero_float) const {
        auto it = seq_binds_.find(c);
        if (it == seq_binds_.end() || it->second.empty()) return nullptr;
        const auto &v = it->second;
        if (forge()) { // a channel at 0 there is meant so
            for (const SeqBind &b : v)
                if (strcasecmp(b.name.c_str(), "wait") == 0) return &b;
            return nullptr;
        }
        const SeqBind *best = &v[0];
        if (!prefer_nonzero_float) return best;
        if (best->interp >= 0 && float_interp_peak(best->interp) > 1e-4f) return best;
        // Winning sequence (e.g. mIdle) keeps this channel at 0 (charge glow, ward shield, charge emitter):
        // fall back to the highest-priority active sequence that drives it > 0.
        for (size_t i = 1; i < v.size(); i++)
            if (v[i].interp >= 0 && float_interp_peak(v[i].interp) > 1e-4f) return &v[i];
        return best;
    }

    // NiPSysMeshEmitter (20.2.0.7): NiPSysModifier (name, order, target, active = 13 B) + NiPSysEmitter
    // (speed, speed var, declination, decl var, planar angle, planar var, colour4, radius, radius var,
    // life span, life var = 56 B) then u32 num meshes + refs.
    // True when the controller chain starting at c animates the object itself (NiTransformController,
    // NiVisController, NiGeomMorpherController, ...). Sequence managers (NiControllerManager,
    // NiMultiTargetTransformController: doors, chests, levers) only play named sequences on demand and leave the
    // object at its bind pose, so they do not count. NiTimeController starts with the next-controller ref.
    bool animates_self(s32 c) const {
        for (int guard = 0; valid(c) && guard < 32; guard++) {
            const std::string &t = type(c);
            if (t != "NiControllerManager" && t != "NiMultiTargetTransformController") return true;
            if (sizes_[(size_t)c] < 4) return false;
            Reader r = block(c);
            c = r.s32_();
        }
        return false;
    }

    void collect_emitter_meshes() {
        for (size_t b = 0; b < type_of_.size(); b++) {
            if (types_[type_of_[b]] != "NiPSysMeshEmitter") continue;
            try {
                Reader r = block((s32)b);
                r.skip(13 + 56);
                u32 n = r.u32_();
                if (n > 4096) continue;
                for (u32 i = 0; i < n; i++) {
                    s32 m = r.s32_();
                    if (valid(m)) emitter_meshes_.insert(m);
                }
            } catch (const std::exception &) {
            }
        }
    }

    // NiControllerSequence (20.2.0.7, Skyrim): NiSequence name (string), num controlled blocks, array grow by,
    // ControlledBlock[n] {interpolator ref, controller ref, priority u8, node name, property type, controller type,
    // controller id, interpolator id (strings)} = 29 B each; then weight, text keys ref, cycle type u32, frequency,
    // start time, stop time, manager ptr, accum root name, u16 anim note array count + refs.
    // A controller bound by several sequences keeps the one named "Idle" (case-insensitive), else the first.
    void collect_sequences() {
        for (size_t b = 0; b < type_of_.size(); b++) {
            if (types_[type_of_[b]] != "NiControllerSequence") continue;
            try {
                Reader r = block((s32)b);
                SeqBind sb;
                sb.name = str(r);
                std::string lname = sb.name;
                for (char &ch : lname) ch = (char)std::tolower((unsigned char)ch);
                sb.prio = seq_priority(lname);
                has_bellows_ |= lname == "bellows", has_wait_ |= lname == "wait";
                u32 n = r.u32_();
                if (n > 4096) continue;
                r.u32_();  // array grow by
                std::vector<std::pair<s32, s32>> cb;  // (interpolator, controller)
                for (u32 i = 0; i < n; i++) {
                    s32 ip = r.s32_(), ct = r.s32_();
                    r.skip(1 + 5 * 4);
                    cb.emplace_back(ip, ct);
                }
                r.f32_();  // weight
                r.s32_();  // text keys
                sb.cycle = r.u32_();
                sb.frequency = r.f32_();
                sb.start = r.f32_();
                sb.stop = r.f32_();
                // Merge float + bool bindings for the same controller within this sequence (NiPSysEmitterCtlr has both).
                std::map<s32, SeqBind> per_seq;
                for (auto &pc : cb) {
                    if (!valid(pc.second) || !valid(pc.first)) continue;
                    auto ins = per_seq.emplace(pc.second, sb);
                    SeqBind &e = ins.first->second;
                    if (type(pc.first) == "NiBoolInterpolator") e.vis_interp = pc.first;
                    else e.interp = pc.first;
                }
                for (auto &kv : per_seq) seq_binds_[kv.first].push_back(std::move(kv.second));
            } catch (const std::exception &) {
            }
        }
        for (auto &kv : seq_binds_) {
            std::stable_sort(kv.second.begin(), kv.second.end(),
                             [](const SeqBind &a, const SeqBind &b) { return a.prio > b.prio; });
        }
    }

    const std::string &type(s32 b) const { return types_[type_of_[(size_t)b]]; }
    bool valid(s32 b) const { return b >= 0 && (size_t)b < type_of_.size(); }

    Reader block(s32 b) const { return Reader(d_ + offs_[(size_t)b], sizes_[(size_t)b]); }
    std::string str(Reader &r) const {
        u32 i = r.u32_();
        return i < strings_.size() ? strings_[i] : std::string();
    }
    static std::string sized_string(Reader &r) {
        u32 n = r.u32_();
        if (n > 4096) throw ParseError("bad sized string");
        return r.str(n);
    }
    void check_consumed(const Reader &r, s32 b) {
        if (r.pos() != r.size()) {
            out_.stats.size_mismatch++;
            if (out_.stats.size_mismatch_types.size() < 16)
                out_.stats.size_mismatch_types.push_back(type(b) + fmt("(%zu/%zu)", r.pos(), r.size()));
        }
    }

    void header() {
        Reader r(d_, n_);
        std::string line;
        for (;;) {
            char c = (char)r.u8_();
            if (c == '\n') break;
            line.push_back(c);
            if (line.size() > 128) throw ParseError("bad NIF header line");
        }
        if (!starts_with(line, "Gamebryo File Format") && !starts_with(line, "NetImmerse File Format"))
            throw ParseError("not a NIF");
        out_.version = r.u32_();
        if (out_.version != 0x14020007) throw ParseError(fmt("unsupported NIF version 0x%08x", out_.version));
        if (r.u8_() != 1) throw ParseError("big-endian NIF");
        out_.user_version = r.u32_();
        u32 nblocks = r.u32_();
        if (out_.user_version >= 10) {
            out_.bs_version = r.u32_();
            for (int i = 0; i < 3; i++) r.skip(r.u8_());  // author, process script, export script
            if (out_.bs_version >= 130) throw ParseError("FO4+ NIF not supported");
        }
        u16 ntypes = r.u16_();
        for (u16 i = 0; i < ntypes; i++) types_.push_back(sized_string(r));
        type_of_.resize(nblocks);
        for (u32 i = 0; i < nblocks; i++) {
            type_of_[i] = r.u16_() & 0x7FFF;
            if (type_of_[i] >= ntypes) throw ParseError("bad block type index");
        }
        sizes_.resize(nblocks);
        for (u32 i = 0; i < nblocks; i++) sizes_[i] = r.u32_();
        u32 nstr = r.u32_();
        r.u32_();  // max length
        strings_.reserve(nstr);
        for (u32 i = 0; i < nstr; i++) strings_.push_back(sized_string(r));
        u32 ngroups = r.u32_();
        r.skip((size_t)ngroups * 4);
        size_t o = r.pos();
        offs_.resize(nblocks);
        for (u32 i = 0; i < nblocks; i++) {
            offs_[i] = o;
            o += sizes_[i];
            if (o > n_) throw ParseError("block size table exceeds file");
            out_.stats.block_types[types_[type_of_[i]]]++;
        }
        footer_ = o;
        out_.blocks.type_names = types_;
        out_.blocks.type_of = type_of_;
        out_.blocks.offs = offs_;
        out_.blocks.sizes = sizes_;
        out_.blocks.strings = strings_;
    }

    void read_net(Reader &r, AVObject &o) {
        o.name = str(r);
        u32 nextra = r.u32_();
        if (nextra > 100000) throw ParseError("bad extra data count");
        for (u32 i = 0; i < nextra; i++) o.extra.push_back(r.s32_());
        o.controller = r.s32_();
    }

    void read_av(Reader &r, AVObject &o) {
        read_net(r, o);
        o.flags = out_.bs_version > 26 ? r.u32_() : r.u16_();
        f32 t[3], R[9], s;
        for (f32 &v : t) v = r.f32_();
        for (f32 &v : R) v = r.f32_();
        s = r.f32_();
        if (out_.bs_version <= 34) {
            u32 np = r.u32_();
            r.skip((size_t)np * 4);
        }
        o.collision = r.s32_();
        // NIF stores the rotation row-major for column vectors (OpenMW / niflib convention).
        for (int i = 0; i < 3; i++) {
            for (int j = 0; j < 3; j++) o.local.m[i * 4 + j] = R[i * 3 + j] * s;
            o.local.m[i * 4 + 3] = t[i];
        }
    }

    static bool is_node_type(const std::string &t) {
        static const std::set<std::string> nodes = {
            "NiNode", "BSFadeNode", "BSLeafAnimNode", "BSTreeNode", "BSMultiBoundNode", "BSOrderedNode",
            "BSValueNode", "BSBlastNode", "BSDamageStage", "BSDebrisNode", "NiBillboardNode", "NiSwitchNode",
            "NiLODNode", "NiSortAdjustNode", "BSRangeNode", "NiBSAnimationNode", "NiBSParticleNode",
            "BSMasterParticleSystem", "AvoidNode", "RootCollisionNode", "NiCamera"};
        return nodes.count(t) != 0;
    }
    static bool is_geom_type(const std::string &t) {
        return t == "NiTriShape" || t == "NiTriStrips" || t == "BSLODTriShape" || t == "BSSegmentedTriShape";
    }

    void visit(s32 b, const Xf &parent, int depth, bool hidden, const Ctx &ctx) {
        if (!valid(b) || depth > 64) return;
        if (visiting_.count(b)) return;
        visiting_.insert(b);
        const std::string &t = type(b);
        if (is_node_type(t)) {
            if (t == "RootCollisionNode" || t == "NiCamera" || t == "AvoidNode") {
                if (!hidden) out_.stats.unhandled[t]++;
            } else {
                node(b, parent, depth, hidden, ctx);
            }
        } else if (is_geom_type(t)) {
            if (!hidden) geom(b, parent, ctx);
            else if (opt_.collision) geom_collision_only(b, parent);
        } else if (hidden) {
        } else if (opt_.particles && (t == "NiParticleSystem" || t == "BSStripParticleSystem")) {
            try {
                psys(b, parent, ctx);
            } catch (const std::exception &e) {
                out_.stats.unhandled[t + " (parse error: " + e.what() + ")"]++;
            }
        } else {
            out_.stats.unhandled[t]++;
            if (t.find("Particle") != std::string::npos || t.find("PSys") != std::string::npos)
                out_.stats.particle_skipped++;
        }
        visiting_.erase(b);
    }

    void show(AVObject &o) const { // opt.shown over its own hidden flag
        if (!opt_.shown) return;
        const auto it = opt_.shown->find(o.name);
        if (it != opt_.shown->end()) o.flags = it->second ? o.flags & ~1u : o.flags | 1u;
    }

    // The topmost of opt.moving this hangs on, or is.
    std::string moves(const Ctx &ctx, const AVObject &o, const Xf &parent) {
        if ((!ctx.moving.empty() && !opt_.moving_nearest) || !opt_.moving || !opt_.moving->count(o.name)) return ctx.moving;
        NifFile::Moving m;
        std::memcpy(m.parent.data(), parent.m, 48);
        std::memcpy(m.local.data(), o.local.m, 48);
        out_.moving.emplace(o.name, m);
        return o.name;
    }

    void record_collision(s32 b, const AVObject &o, const Xf &w, bool hidden, const std::string &moving = "") {
        if (!opt_.collision || o.collision < 0) return;
        NifCollisionRef c;
        c.block = o.collision;
        c.owner = b;
        c.owner_name = o.name;
        std::memcpy(c.world, w.m, sizeof c.world);
        c.hidden = hidden;
        c.moving = moving;
        out_.collisions.push_back(c);
    }

    void geom_collision_only(s32 b, const Xf &parent) {
        Reader r = block(b);
        AVObject o;
        read_av(r, o);
        record_collision(b, o, Xf::mul(parent, o.local), true);
    }

    void node(s32 b, const Xf &parent, int depth, bool hidden, const Ctx &pctx) {
        Reader r = block(b);
        AVObject o;
        read_av(r, o);
        if (o.collision >= 0 && !hidden) out_.stats.collision_objects++;
        if (depth == 0 && opt_.ref_root) {
            const Xf id;
            bool same = true;
            for (int i = 0; i < 12; i++) same = same && std::fabs(o.local.m[i] - id.m[i]) < 1e-5f;
            out_.stats.root_xf_dropped += !same;
            o.local = id;
        }
        std::memcpy(out_.node_local[o.name].data(), o.local.m, 48);
        if (opt_.node_local) {
            const auto it = opt_.node_local->find(o.name);
            if (it != opt_.node_local->end()) std::memcpy(o.local.m, it->second.data(), 48);
        }
        show(o);
        if (depth == 1 && pctx.mps_root && type(b) == "NiNode") {
            // BSMasterParticleSystem add-on NIFs (MPSFlamesFire, MPSFrostMAGIceSpray, MPSFireBoltFire01) author a
            // -90 deg X rotation on their root child NiNode, which Skyrim replaces with the host BSValueNode's world
            // frame when attaching the add-on emitter. Composing both double-rotates sprays straight into the ground.
            o.local = Xf();
        }
        Xf w = Xf::mul(parent, o.local);
        node_world_[b] = w;
        if (opt_.node_worlds && !out_.node_world_by_name.count(o.name)) {
            std::array<f32, 12> a;
            std::memcpy(a.data(), w.m, 48);
            out_.node_world_by_name[o.name] = a;
            out_.node_parent_by_name[o.name] = pctx.parent;
        }
        if ((o.flags & 1) && b != unhide_) {
            if (!hidden) out_.stats.hidden_skipped++;
            if (!opt_.collision) return;
            hidden = true;
        }
        const std::string moving = moves(pctx, o, parent);
        record_collision(b, o, w, hidden, moving);
        u32 nch = r.u32_();
        if (nch > 100000) throw ParseError("bad child count");
        std::vector<s32> ch(nch);
        for (auto &c : ch) c = r.s32_();
        u32 neff = r.u32_();
        r.skip((size_t)neff * 4);
        const std::string &t = type(b);
        u16 bb_mode = 0;
        if (t == "NiBillboardNode") bb_mode = r.u16_(); // Billboard Mode (since 10.1.0.0)
        if (t == "NiSwitchNode" || t == "NiLODNode") {
            r.u16_();
            u32 idx = r.u32_();
            if (t == "NiLODNode") idx = 0;  // highest detail
            if (idx < ch.size()) ch = {ch[idx]};
            else ch.clear();
        }
        if (t == "BSValueNode" && opt_.particles && !hidden) {  // T-PARTICLES add-on node: Value (uint), flags (byte)
            NifValueNode vn;
            vn.name = o.name;
            vn.value = r.u32_();
            vn.flags = r.u8_();
            std::memcpy(vn.world, w.m, sizeof vn.world);
            check_consumed(r, b);
            out_.value_nodes.push_back(vn);
        }
        /* T-INTROVIS: destructible statics (Helgen's stockade barricade) hold one BSDamageStage node per damage stage,
         * all flagged hidden; the game shows the current stage. Undamaged = the first stage: draw it, drop the later ones.
         * Before, every stage was skipped and the mesh had no geometry ("not found in any pak" at runtime). */
        s32 unhide = -1;
        {
            std::vector<s32> keep;
            for (s32 c : ch) {
                if (!valid(c) || type(c) != "BSDamageStage") keep.push_back(c);
                else if (unhide < 0) keep.push_back(unhide = c);
            }
            if (unhide >= 0) ch.swap(keep);
        }
        Ctx ctx = pctx;
        ctx.parent = o.name;
        ctx.moving = moving;
        if (animates_self(o.controller) || t == "NiBSAnimationNode") ctx.animated = true;
        if (is_editor_marker_name(o.name)) ctx.editor = true;
        if (pctx.scb_level && is_scb_name(o.name)) ctx.scb = true;
        ctx.scb_level = depth == 0 || (pctx.scb_level && is_fadenode_name(o.name));
        if (t == "NiBSParticleNode" || t == "BSMasterParticleSystem") ctx.particle = true;
        ctx.mps_root = (depth == 0 && t == "BSMasterParticleSystem");
        if (t == "NiBillboardNode") {
            ctx.billboard = true;
            std::copy(w.m, w.m + 12, ctx.billboard_xf);
            ctx.billboard_mode = bb_mode;
            ctx.billboard_node = b;
        }
        for (s32 c : ch) {
            s32 prev = unhide_;
            if (c == unhide) unhide_ = c;
            visit(c, w, depth + 1, hidden, ctx);
            unhide_ = prev;
        }
    }

    void geom(s32 b, const Xf &parent, const Ctx &ctx) {
        Reader r = block(b);
        AVObject o;
        read_av(r, o);
        show(o);
        if (o.collision >= 0) out_.stats.collision_objects++;
        if ((o.flags & 1) && b != unhide_ && !(opt_.particles && emitter_meshes_.count(b))) {
            out_.stats.hidden_skipped++;
            record_collision(b, o, Xf::mul(parent, o.local), true);
            return;
        }
        const std::string moving = moves(ctx, o, parent);
        record_collision(b, o, Xf::mul(parent, o.local), false, moving);
        s32 data = r.s32_();
        s32 skin = r.s32_();
        u32 nmat = r.u32_();
        if (nmat > 1000) throw ParseError("bad material count");
        r.skip((size_t)nmat * 8);
        r.s32_();  // active material
        r.u8_();   // needs update (20.2.0.7)
        s32 shader = -1, alpha = -1;
        if (out_.bs_version > 34) {
            shader = r.s32_();
            alpha = r.s32_();
        }
        if (skin >= 0 && !opt_.skinned) { out_.stats.skinned_skipped++; return; }
        if (!valid(data)) { out_.stats.geom_no_data++; return; }
        GeomData gd;
        const std::string &dt = type(data);
        if (dt == "NiTriShapeData") read_tri_shape_data(data, gd);
        else if (dt == "NiTriStripsData") read_tri_strips_data(data, gd);
        else { out_.stats.unhandled[dt]++; return; }
        NifGeom g;
        g.name = o.name;
        g.block_type = type(b);
        g.block_index = (u32)b;
        g.degenerate_dropped = gd.degenerate;
        g.from_strips = gd.strips;
        g.has_controller = animates_self(o.controller);
        g.parent_animated = ctx.animated;
        g.editor_marker = ctx.editor || is_editor_marker_name(o.name);
        g.scabbard = ctx.scb || (ctx.scb_level && is_scb_name(o.name));
        g.emitter_mesh = emitter_meshes_.count(b) != 0;
        g.under_particle_node = ctx.particle;
        g.billboard = ctx.billboard;
        std::copy(ctx.billboard_xf, ctx.billboard_xf + 12, g.billboard_xf);
        g.billboard_mode = ctx.billboard_mode;
        g.billboard_node = ctx.billboard_node;
        g.parent_name = ctx.parent;
        g.moving = moving;
        if (g.editor_marker) out_.stats.editor_markers++;
        if (g.emitter_mesh) out_.stats.emitter_meshes++;
        // tangents from NiBinaryExtraData "Tangent space (binormal & tangent vectors)" if not in data
        if (gd.tan.empty() && !gd.nrm.empty()) {
            for (s32 e : o.extra) {
                if (!valid(e) || type(e) != "NiBinaryExtraData") continue;
                Reader er = block(e);
                std::string nm = str(er);
                if (nm.find("Tangent space") == std::string::npos) continue;
                u32 sz = er.u32_();
                size_t nv = gd.pos.size() / 3;
                if (sz != nv * 24) continue;
                gd.tan.resize(nv * 3);
                gd.bitan.resize(nv * 3);
                er.bytes(gd.tan.data(), nv * 12);
                er.bytes(gd.bitan.data(), nv * 12);
                g.tangent_from_extra = true;
            }
        }
        read_material(shader, alpha, g.mat);
        // bake transform
        size_t nv = gd.pos.size() / 3;
        g.pos.resize(nv * 3);
        bool id = parent.identity() && o.local.identity();
        Xf w = Xf::mul(parent, o.local);
        for (size_t i = 0; i < nv; i++) {
            if (id) std::memcpy(&g.pos[i * 3], &gd.pos[i * 3], 12);
            else w.point(&gd.pos[i * 3], &g.pos[i * 3]);
        }
        w.point(gd.bound, g.bound);
        g.bound[3] = gd.bound[3] * std::sqrt(w.m[0] * w.m[0] + w.m[4] * w.m[4] + w.m[8] * w.m[8]);
        auto xdir = [&](std::vector<f32> &src, std::vector<f32> &dst) {
            if (src.empty()) return;
            dst.resize(nv * 3);
            for (size_t i = 0; i < nv; i++) w.dir(&src[i * 3], &dst[i * 3]);
        };
        xdir(gd.nrm, g.nrm);
        xdir(gd.tan, g.tan);
        xdir(gd.bitan, g.bitan);
        g.uv = std::move(gd.uv);
        g.col = std::move(gd.col);
        g.tris = std::move(gd.tris);
        if (skin >= 0) {
            g.skinned = true;
            std::memcpy(g.skin.shape_world, w.m, sizeof w.m);
            read_skin(skin, (u32)nv, g.skin);
        }
        out_.geoms.push_back(std::move(g));
    }

    // NiGeometryData common part. Returns number of vertices.
    u32 read_geom_data(Reader &r, GeomData &g) {
        r.s32_();  // group id
        u32 nv = r.u16_();
        r.u8_();   // keep flags
        r.u8_();   // compress flags
        if (r.u8_()) {
            g.pos.resize(nv * 3);
            r.bytes(g.pos.data(), nv * 12);
        }
        u16 vflags = r.u16_();
        if (out_.bs_version > 34) r.u32_();  // material CRC (bs 20.2.0.7)
        bool has_n = r.u8_() != 0;
        if (has_n) {
            g.nrm.resize(nv * 3);
            r.bytes(g.nrm.data(), nv * 12);
            if (vflags & 0x1000) {
                // nif.xml order: "Tangents" then "Bitangents". Mapping onto dP/du / dP/dv is decided in
                // mesh.cpp (validated against computed tangents, see report).
                g.tan.resize(nv * 3);
                g.bitan.resize(nv * 3);
                r.bytes(g.tan.data(), nv * 12);
                r.bytes(g.bitan.data(), nv * 12);
            }
        }
        for (f32 &v : g.bound) v = r.f32_();  // center + radius
        if (r.u8_()) {
            g.col.resize(nv * 4);
            r.bytes(g.col.data(), nv * 16);
        }
        u32 nuv = (out_.bs_version > 0) ? (vflags & 1) : (vflags & 0x3F);
        if (nuv) {
            g.uv.resize(nv * 2);
            r.bytes(g.uv.data(), nv * 8);
            r.skip((size_t)(nuv - 1) * nv * 8);
        }
        r.u16_();  // consistency flags
        r.s32_();  // additional data
        if (g.pos.empty()) throw ParseError("geometry without vertices");
        return nv;
    }

    void read_tri_shape_data(s32 b, GeomData &g) {
        Reader r = block(b);
        u32 nv = read_geom_data(r, g);
        u32 ntri = r.u16_();
        r.u32_();  // num triangle points
        bool has = r.u8_() != 0;
        if (has) {
            for (u32 i = 0; i < ntri; i++) {
                u32 a = r.u16_(), bb = r.u16_(), c = r.u16_();
                if (a >= nv || bb >= nv || c >= nv) throw ParseError("triangle index out of range");
                if (a == bb || bb == c || a == c) { g.degenerate++; continue; }
                g.tris.insert(g.tris.end(), {a, bb, c});
            }
        }
        u32 nmatch = r.u16_();
        for (u32 i = 0; i < nmatch; i++) r.skip((size_t)r.u16_() * 2);
        check_consumed(r, b);
    }

    void read_tri_strips_data(s32 b, GeomData &g) {
        Reader r = block(b);
        u32 nv = read_geom_data(r, g);
        g.strips = true;
        r.u16_();  // num triangles
        u32 ns = r.u16_();
        std::vector<u16> lens(ns);
        for (auto &l : lens) l = r.u16_();
        if (r.u8_()) {
            for (u32 s = 0; s < ns; s++) {
                std::vector<u32> st(lens[s]);
                for (auto &v : st) {
                    v = r.u16_();
                    if (v >= nv) throw ParseError("strip index out of range");
                }
                for (size_t i = 2; i < st.size(); i++) {
                    u32 a = st[i - 2], bb = st[i - 1], c = st[i];
                    if (i & 1) std::swap(bb, c);
                    if (a == bb || bb == c || a == c) { g.degenerate++; continue; }
                    g.tris.insert(g.tris.end(), {a, bb, c});
                }
            }
        }
        check_consumed(r, b);
    }

    // NiTransform: rotation (row-major for column vectors), translation, scale -> 3x4.
    static void read_transform(Reader &r, f32 *m) {
        f32 R[9], t[3];
        for (f32 &v : R) v = r.f32_();
        for (f32 &v : t) v = r.f32_();
        f32 s = r.f32_();
        for (int i = 0; i < 3; i++) {
            for (int j = 0; j < 3; j++) m[i * 4 + j] = R[i * 3 + j] * s;
            m[i * 4 + 3] = t[i];
        }
    }

    void read_skin(s32 inst, u32 nv, NifSkin &sk) {
        if (!valid(inst)) throw ParseError("bad skin instance ref");
        const std::string &it = type(inst);
        if (it != "NiSkinInstance" && it != "BSDismemberSkinInstance")
            throw ParseError("unsupported skin instance " + it);
        sk.instance_type = it;
        Reader r = block(inst);
        s32 data = r.s32_();
        s32 part = r.s32_();
        s32 skel = r.s32_();
        u32 nb = r.u32_();
        if (nb > 1024) throw ParseError("bad bone count");
        for (u32 i = 0; i < nb; i++) sk.bone_blocks.push_back(r.s32_());
        std::vector<std::pair<u16, u16>> dism;
        if (it == "BSDismemberSkinInstance") {
            u32 np = r.u32_();
            if (np > 1024) throw ParseError("bad dismember partition count");
            for (u32 i = 0; i < np; i++) {
                u16 f = r.u16_(), bp = r.u16_();
                dism.push_back({f, bp});
            }
        }
        check_consumed(r, inst);
        if (valid(skel)) {
            Reader sr = block(skel);
            AVObject so;
            read_net(sr, so);
            sk.skeleton_root = so.name;
        }
        for (s32 bb : sk.bone_blocks) {
            std::string nm;
            if (valid(bb)) {
                Reader br = block(bb);
                AVObject bo;
                read_net(br, bo);
                nm = bo.name;
            }
            sk.bone_names.push_back(nm);
        }
        // NiSkinData
        if (!valid(data) || type(data) != "NiSkinData") throw ParseError("skin without NiSkinData");
        {
            Reader dr = block(data);
            read_transform(dr, sk.overall);
            u32 dnb = dr.u32_();
            if (dnb != nb) throw ParseError("NiSkinData bone count mismatch");
            bool has_w = dr.u8_() != 0;
            if (has_w) sk.vertex_weights.resize(nv);
            sk.skin_to_bone.resize(nb);
            for (u32 i = 0; i < nb; i++) {
                read_transform(dr, sk.skin_to_bone[i].data());
                dr.skip(16);  // bounding sphere
                u32 n = dr.u16_();
                if (has_w) {
                    for (u32 k = 0; k < n; k++) {
                        u16 vi = dr.u16_();
                        f32 wt = dr.f32_();
                        if (vi < nv) sk.vertex_weights[vi].push_back({(u16)i, wt});
                    }
                }
            }
            check_consumed(dr, data);
        }
        // NiSkinPartition
        if (valid(part) && type(part) == "NiSkinPartition") {
            Reader pr = block(part);
            u32 np = pr.u32_();
            if (np > 4096) throw ParseError("bad skin partition count");
            for (u32 p = 0; p < np; p++) {
                NifSkinPartition sp;
                u32 pnv = pr.u16_(), pnt = pr.u16_(), pnb = pr.u16_(), pns = pr.u16_(), pnw = pr.u16_();
                sp.weights_per_vertex = pnw;
                sp.bones.resize(pnb);
                for (auto &v : sp.bones) {
                    v = pr.u16_();
                    if (v >= nb) throw ParseError("partition bone out of range");
                }
                if (pr.u8_()) {
                    sp.vmap.resize(pnv);
                    for (auto &v : sp.vmap) {
                        v = pr.u16_();
                        if (v >= nv) throw ParseError("partition vertex map out of range");
                    }
                } else {
                    for (u32 i = 0; i < pnv; i++) sp.vmap.push_back((u16)i);
                }
                if (pr.u8_()) {
                    sp.weights.resize((size_t)pnv * pnw);
                    pr.bytes(sp.weights.data(), sp.weights.size() * 4);
                }
                std::vector<u16> lens(pns);
                for (auto &l : lens) l = pr.u16_();
                if (pr.u8_()) {
                    if (pns) {
                        for (u32 s = 0; s < pns; s++) {
                            std::vector<u32> st(lens[s]);
                            for (auto &v : st) v = pr.u16_();
                            for (size_t i = 2; i < st.size(); i++) {
                                u32 a = st[i - 2], bb = st[i - 1], c = st[i];
                                if (i & 1) std::swap(bb, c);
                                if (a == bb || bb == c || a == c) { sp.degenerate++; continue; }
                                sp.tris.insert(sp.tris.end(), {a, bb, c});
                            }
                        }
                    } else {
                        for (u32 i = 0; i < pnt; i++) {
                            u32 a = pr.u16_(), bb = pr.u16_(), c = pr.u16_();
                            if (a == bb || bb == c || a == c) { sp.degenerate++; continue; }
                            sp.tris.insert(sp.tris.end(), {a, bb, c});
                        }
                    }
                }
                for (u32 t : sp.tris)
                    if (t >= pnv) throw ParseError("partition triangle index out of range");
                if (pr.u8_()) {
                    sp.bone_idx.resize((size_t)pnv * pnw);
                    pr.bytes(sp.bone_idx.data(), sp.bone_idx.size());
                }
                pr.u16_();  // unknown short (20.2.0.7: present per partition, verified via the block size table)
                if (p < dism.size()) {
                    sp.part_flags = dism[p].first;
                    sp.body_part = dism[p].second;
                }
                sk.parts.push_back(std::move(sp));
            }
            check_consumed(pr, part);
        }
    }

    void resolve_skin_bones() {
        for (auto &g : out_.geoms) {
            if (!g.skinned) continue;
            NifSkin &sk = g.skin;
            sk.bone_world.resize(sk.bone_blocks.size());
            sk.bone_world_valid.assign(sk.bone_blocks.size(), 0);
            for (size_t i = 0; i < sk.bone_blocks.size(); i++) {
                auto itw = node_world_.find(sk.bone_blocks[i]);
                if (itw == node_world_.end()) continue;
                std::memcpy(sk.bone_world[i].data(), itw->second.m, 48);
                sk.bone_world_valid[i] = 1;
            }
        }
    }

    // ---- T-PARTICLES: particle systems (nif.xml 20.2.0.7, BSVER 83) ----
    // Node pointers (emitter object, gravity object) and emitter meshes are resolved after the walk (resolve_particles)
    // because the scene graph may visit them after the particle system.
    struct PsysPending {
        s32 emitter_obj = -1;
        std::vector<s32> mesh_blocks;
        std::vector<s32> gravity_obj;  // parallel to NifParticleSystem::gravity
    };
    std::vector<PsysPending> psys_pend_;

    static void read_color4(Reader &r, f32 *c) {
        for (int k = 0; k < 4; k++) c[k] = r.f32_();
    }

    void psys(s32 b, const Xf &parent, const Ctx &ctx) {
        Reader r = block(b);
        AVObject o;
        read_av(r, o);
        if (o.flags & 1) { out_.stats.hidden_skipped++; return; }
        NifParticleSystem ps;
        ps.name = o.name;
        ps.block_type = type(b);
        ps.block = (u32)b;
        Xf w = Xf::mul(parent, o.local);
        std::memcpy(ps.world, w.m, sizeof ps.world);
        ps.animated = ctx.animated;
        // NiGeometry (Skyrim LE): data, skin instance, material data, shader, alpha
        s32 data = r.s32_();
        r.s32_();
        u32 nmat = r.u32_();
        if (nmat > 1000) throw ParseError("bad material count");
        r.skip((size_t)nmat * 8);
        r.s32_();  // active material
        r.u8_();   // dirty flag
        s32 shader = -1, alpha = -1;
        if (out_.bs_version > 34) {
            shader = r.s32_();
            alpha = r.s32_();
        }
        if (out_.bs_version >= 83) r.skip(8);  // far begin / far end / near begin / near end (u16 each)
        ps.world_space = r.u8_() != 0;
        u32 nm = r.u32_();
        if (nm > 256) throw ParseError("bad modifier count");
        std::vector<s32> mods(nm);
        for (auto &m : mods) m = r.s32_();
        check_consumed(r, b);
        read_material(shader, alpha, ps.mat);
        ps.has_shader = valid(shader);
        if (valid(data) && (type(data) == "NiPSysData" || type(data) == "BSStripPSysData")) read_psys_data(data, ps);
        PsysPending pend;
        for (s32 m : mods) {
            if (!valid(m)) continue;
            ps.modifiers.push_back(type(m));
            try {
                read_psys_modifier(m, ps, pend);
            } catch (const std::exception &e) {
                ps.warnings.push_back(type(m) + ": " + e.what());
            }
        }
        std::set<s32> seen;
        for (s32 c = o.controller, guard = 0; valid(c) && guard < 32 && seen.insert(c).second; guard++) {
            s32 next = -1;
            try {
                next = read_psys_controller(c, ps);
            } catch (const std::exception &e) {
                ps.warnings.push_back(type(c) + ": " + e.what());
                Reader cr = block(c);
                next = cr.s32_();
            }
            c = next;
        }
        out_.psys.push_back(std::move(ps));
        psys_pend_.push_back(std::move(pend));
    }

    // NiGeometryData for NiPSysData (BSVER > 34): no per-particle arrays (#BS202#); BS Max Vertices instead of
    // Num Vertices; then NiParticlesData flags + sub-texture offsets, NiPSysData Has Rotation Speeds.
    void read_psys_data(s32 b, NifParticleSystem &ps) {
        Reader r = block(b);
        r.s32_();                    // group id
        ps.max_particles = r.u16_(); // BS Max Vertices
        r.u8_();                     // keep flags
        r.u8_();                     // compress flags
        r.u8_();                     // has vertices (arrays have Num Vertices = 0 entries: absent for BS 20.2)
        r.u16_();                    // BS data flags
        r.u32_();                    // material CRC
        r.u8_();                     // has normals (no array, see above)
        r.skip(16);                  // bounding sphere
        r.u8_();                     // has vertex colours (no array)
        r.u16_();                    // consistency
        r.s32_();                    // additional data
        r.u8_();                     // has radii
        r.u16_();                    // num active
        r.u8_();                     // has sizes
        r.u8_();                     // has rotations
        r.u8_();                     // has rotation angles
        r.u8_();                     // has rotation axes
        r.u8_();                     // has texture indices
        u32 ns = r.u32_();
        if (ns > 4096) throw ParseError("bad sub-texture count");
        for (u32 i = 0; i < ns; i++) {
            std::array<f32, 4> v;
            for (auto &x : v) x = r.f32_();
            ps.subtex.push_back(v);
        }
        r.f32_();                    // aspect ratio
        r.u16_();                    // aspect flags
        r.skip(12);                  // speed to aspect: aspect 2, speed 1, speed 2
        r.u8_();                     // has rotation speeds
        if (type(b) == "BSStripPSysData") r.skip(2 + 4 + 4 + 1);
        check_consumed(r, b);
    }

    void read_psys_modifier(s32 m, NifParticleSystem &ps, PsysPending &pend) {
        const std::string &t = type(m);
        Reader r = block(m);
        str(r);                      // name
        r.u32_();                    // order
        r.s32_();                    // target
        bool active = r.u8_() != 0;
        auto emitter_base = [&]() {
            ps.speed = r.f32_(); ps.speed_var = r.f32_();
            ps.decl = r.f32_(); ps.decl_var = r.f32_();
            ps.planar = r.f32_(); ps.planar_var = r.f32_();
            read_color4(r, ps.init_color);
            ps.radius = r.f32_(); ps.radius_var = r.f32_();
            ps.life = r.f32_(); ps.life_var = r.f32_();
        };
        const bool first_emitter = ps.emitter_type.empty();
        if (t == "NiPSysBoxEmitter" || t == "NiPSysSphereEmitter" || t == "NiPSysCylinderEmitter") {
            if (!first_emitter) { ps.unhandled.push_back(t + " (second emitter)"); return; }
            if (!active) { ps.unhandled.push_back(t + " (inactive)"); return; }
            ps.emitter_type = t;
            emitter_base();
            pend.emitter_obj = r.s32_();
            if (t == "NiPSysBoxEmitter") { ps.dims[0] = r.f32_(); ps.dims[1] = r.f32_(); ps.dims[2] = r.f32_(); }
            else if (t == "NiPSysSphereEmitter") ps.dims[0] = r.f32_();
            else { ps.dims[0] = r.f32_(); ps.dims[1] = r.f32_(); }
        } else if (t == "NiPSysMeshEmitter") {
            if (!first_emitter) { ps.unhandled.push_back(t + " (second emitter)"); return; }
            if (!active) { ps.unhandled.push_back(t + " (inactive)"); return; }
            ps.emitter_type = t;
            emitter_base();
            u32 n = r.u32_();
            if (n > 4096) throw ParseError("bad emitter mesh count");
            for (u32 i = 0; i < n; i++) pend.mesh_blocks.push_back(r.s32_());
            ps.mesh_velocity_type = r.u32_();
            ps.mesh_emit_from = r.u32_();
            for (f32 &v : ps.mesh_axis) v = r.f32_();
        } else if (t == "BSPSysSimpleColorModifier") {
            ps.simple_color = active;
            ps.fade_in = r.f32_();
            ps.fade_out = r.f32_();
            for (f32 &v : ps.color_t) v = r.f32_();
            for (auto &c : ps.colors) read_color4(r, c);
        } else if (t == "BSPSysScaleModifier") {
            u32 n = r.u32_();
            if (n > 4096) throw ParseError("bad scale count");
            std::vector<f32> s(n);
            for (f32 &v : s) v = r.f32_();
            if (active) ps.scales = std::move(s);
        } else if (t == "NiPSysRotationModifier") {
            ps.rotation = active;
            ps.rot_speed = r.f32_();
            ps.rot_speed_var = r.f32_();
            ps.rot_angle = r.f32_();
            ps.rot_angle_var = r.f32_();
            ps.rot_random_sign = r.u8_() != 0;
            r.u8_();       // random axis (billboards rotate in the screen plane)
            r.skip(12);    // axis
        } else if (t == "NiPSysGravityModifier") {
            NifParticleSystem::Gravity g;
            pend.gravity_obj.push_back(r.s32_());
            for (f32 &v : g.axis) v = r.f32_();
            g.decay = r.f32_();
            g.strength = r.f32_();
            g.force = r.u32_();
            g.turbulence = r.f32_();
            g.turbulence_scale = r.f32_();
            g.world_aligned = r.u8_() != 0;
            g.active = active;
            ps.gravity.push_back(g);
        } else if (t == "NiPSysBombModifier") {  // pushes away from a node, or (deltaV < 0) pulls to it
            NifParticleSystem::Gravity g;
            pend.gravity_obj.push_back(r.s32_());
            r.skip(12);  // the axis of cylinder and plane symmetry
            g.decay = r.f32_();
            g.strength = -r.f32_();
            g.force = 1;
            g.active = active;
            ps.gravity.push_back(g);
        } else if (t == "NiPSysDragModifier") {
            r.s32_();      // drag object
            r.skip(12);    // drag axis (isotropic drag on the runtime)
            ps.drag_pct = r.f32_();
            ps.drag_range = r.f32_();
            ps.drag_falloff = r.f32_();
            ps.drag = active;
        } else if (t == "BSPSysSubTexModifier") {
            for (f32 &v : ps.subtex_params) v = r.f32_();
            ps.subtex_mod = active;
        } else if (t == "BSPSysLODModifier") {
            for (f32 &v : ps.lod_params) v = r.f32_();
            ps.lod = active;
        } else if (t == "NiPSysAgeDeathModifier") {
            bool spawn = r.u8_() != 0;
            r.s32_();
            if (spawn) ps.unhandled.push_back("NiPSysAgeDeathModifier (spawn on death)");
        } else if (t == "NiPSysPositionModifier" || t == "NiPSysBoundUpdateModifier" || t == "NiPSysSpawnModifier" ||
                   t == "BSPSysStripUpdateModifier") {
            return;  // implicit in the runtime (position integration, bounds) / only used by spawn-on-death
        } else {
            ps.unhandled.push_back(t);
            return;
        }
        check_consumed(r, m);
    }

    // Returns the next controller of the chain.
    s32 read_psys_controller(s32 c, NifParticleSystem &ps) {
        const std::string &t = type(c);
        Reader r = block(c);
        s32 next = r.s32_();
        if (t == "NiPSysUpdateCtlr") return next;
        const bool multi = t == "BSPSysMultiTargetEmitterCtlr";  // add-on (MPS) systems: + max emitters, master psys
        const bool is_rad = t == "NiPSysEmitterInitialRadiusCtlr";
        const bool is_life = t == "NiPSysEmitterLifeSpanCtlr";
        const bool is_spd = t == "NiPSysEmitterSpeedCtlr";
        if (is_rad || is_life || is_spd) {
            u16 flags = r.u16_();
            r.f32_(); r.f32_(); r.f32_(); r.f32_(); // freq, phase, start, stop
            r.s32_(); // target
            s32 interp = r.s32_();
            str(r);   // modifier name
            check_consumed(r, c);
            const SeqBind *sb = pick_seq_bind(c, true);
            if (sb && (!valid(interp) || type(interp).compare(0, 8, "NiBlend") == 0 || (flags & 0x20u)))
                if (valid(sb->interp)) interp = sb->interp;
            f32 v = float_interp_peak(interp);
            if (v > 1e-4f) {
                if (is_rad) ps.radius = v;
                else if (is_life) ps.life = v;
                else if (is_spd) ps.speed = v;
            }
            return next;
        }
        if (t != "NiPSysEmitterCtlr" && !multi) {
            ps.unhandled.push_back(t);
            return next;
        }
        NifShaderAnim a;
        a.source = NifShaderAnim::EFFECT_FLOAT;
        a.ctlr_type = t;
        a.flags = r.u16_();
        a.frequency = r.f32_();
        a.phase = r.f32_();
        a.start = r.f32_();
        a.stop = r.f32_();
        r.s32_();  // target
        s32 interp = r.s32_();
        str(r);    // modifier name
        s32 vis = r.s32_();
        if (multi) {
            r.u16_();  // max emitters
            r.s32_();  // master particle system
        }
        check_consumed(r, c);
        const SeqBind *sb = pick_seq_bind(c, true);
        if (sb && (!valid(interp) || type(interp).compare(0, 8, "NiBlend") == 0 || (a.flags & 0x20u))) {
            // manager controlled: the sequence supplies the interpolator and the timing
            if (valid(sb->interp) && type(sb->interp) == "NiFloatInterpolator") interp = sb->interp;
            if (valid(sb->vis_interp) && type(sb->vis_interp) == "NiBoolInterpolator") vis = sb->vis_interp;
            a.sequence = sb->name;
            a.flags = (u16)((a.flags & ~6u) | ((sb->cycle & 3u) << 1));
            a.frequency = sb->frequency;
            a.phase = 0;
            a.start = sb->start;
            a.stop = sb->stop;
        }
        if (valid(interp)) read_anim_interpolator(interp, a);
        ps.birth = a;
        ps.has_birth = valid(interp) && a.interp_type == "NiFloatInterpolator";
        if (valid(vis) && type(vis) == "NiBoolInterpolator") {
            Reader vr = block(vis);
            ps.vis_value = vr.u8_();
            s32 vd = vr.s32_();
            if (valid(vd) && type(vd) == "NiBoolData") {
                Reader dr = block(vd);
                u32 n = dr.u32_();
                if (n > 4096) throw ParseError("bad bool key count");
                if (n) {
                    u32 kt = dr.u32_();
                    for (u32 i = 0; i < n; i++) {
                        f32 tm = dr.f32_();
                        u8 v = dr.u8_();
                        if (kt == 2) dr.skip(2);
                        else if (kt == 3) dr.skip(12);
                        ps.vis_keys.push_back({tm, v});
                    }
                }
                check_consumed(dr, vd);
            }
        }
        return next;
    }

    void resolve_particles() {
        for (size_t i = 0; i < out_.psys.size() && i < psys_pend_.size(); i++) {
            NifParticleSystem &ps = out_.psys[i];
            const PsysPending &pd = psys_pend_[i];
            auto world_of = [&](s32 obj, f32 *m) -> bool {
                auto it = node_world_.find(obj);
                if (it != node_world_.end()) { std::memcpy(m, it->second.m, 48); return true; }
                if (valid(obj) && obj == (s32)ps.block) { std::memcpy(m, ps.world, 48); return true; }
                return false;
            };
            if (!ps.emitter_type.empty() && ps.emitter_type != "NiPSysMeshEmitter") {
                ps.emitter_world_valid = world_of(pd.emitter_obj, ps.emitter_world);
                if (!ps.emitter_world_valid) {
                    std::memcpy(ps.emitter_world, ps.world, sizeof ps.world);  // fallback: the system's own node
                    ps.warnings.push_back("emitter object not in the scene graph: system node used");
                }
            }
            for (size_t g = 0; g < ps.gravity.size() && g < pd.gravity_obj.size(); g++) {
                f32 m[12];
                if (!world_of(pd.gravity_obj[g], m)) std::memcpy(m, ps.world, sizeof m);
                NifParticleSystem::Gravity &gr = ps.gravity[g];
                gr.pos[0] = m[3]; gr.pos[1] = m[7]; gr.pos[2] = m[11];
                if (!gr.world_aligned) {
                    Xf x;
                    std::memcpy(x.m, m, 48);
                    f32 a[3];
                    x.dir(gr.axis, a);
                    std::memcpy(gr.axis, a, sizeof a);
                }
            }
            if (ps.emitter_type == "NiPSysMeshEmitter") {
                std::set<s32> want(pd.mesh_blocks.begin(), pd.mesh_blocks.end());
                for (const NifGeom &g : out_.geoms) {
                    if (!want.count((s32)g.block_index)) continue;
                    // sample points: vertices (emit from vertices), else triangle centres (faces / edges / surfaces)
                    if (ps.mesh_emit_from == 0 || g.tris.empty()) {
                        ps.mesh_points.insert(ps.mesh_points.end(), g.pos.begin(), g.pos.end());
                        ps.mesh_normals.insert(ps.mesh_normals.end(), g.nrm.begin(), g.nrm.end());
                    } else {
                        for (size_t t = 0; t + 2 < g.tris.size() && !g.nrm.empty(); t += 3)
                            for (int k = 0; k < 3; k++)
                                ps.mesh_normals.push_back(g.nrm[g.tris[t] * 3 + k] + g.nrm[g.tris[t + 1] * 3 + k] + g.nrm[g.tris[t + 2] * 3 + k]);
                        for (size_t t = 0; t + 2 < g.tris.size(); t += 3)
                            for (int k = 0; k < 3; k++)
                                ps.mesh_points.push_back((g.pos[g.tris[t] * 3 + k] + g.pos[g.tris[t + 1] * 3 + k] +
                                                          g.pos[g.tris[t + 2] * 3 + k]) / 3.f);
                    }
                }
                if (ps.mesh_points.empty()) ps.warnings.push_back("mesh emitter without resolvable shapes");
            }
        }
    }

    // T-FXANIM: shader-property controllers. Walks the NiTimeController chain from `c` and parses the float/colour
    // controllers that drive shader values (see NifShaderAnim). Anything else in the chain is counted, not parsed.
    void read_shader_controllers(s32 c, NifMaterial &m, bool alpha_prop) {
        std::set<s32> seen;
        for (int guard = 0; valid(c) && guard < 32 && seen.insert(c).second; guard++) {
            const std::string &t = type(c);
            NifShaderAnim a;
            a.ctlr_type = t;
            bool known = true;
            if (t == "BSEffectShaderPropertyFloatController") a.source = NifShaderAnim::EFFECT_FLOAT;
            else if (t == "BSEffectShaderPropertyColorController") a.source = NifShaderAnim::EFFECT_COLOR, a.ncomp = 3;
            else if (t == "BSLightingShaderPropertyFloatController") a.source = NifShaderAnim::LIGHTING_FLOAT;
            else if (t == "BSLightingShaderPropertyColorController") a.source = NifShaderAnim::LIGHTING_COLOR, a.ncomp = 3;
            else if (t == "BSNiAlphaPropertyTestRefController") a.source = NifShaderAnim::ALPHA_TEST_REF;
            else known = false;
            if (alpha_prop != (known && a.source == NifShaderAnim::ALPHA_TEST_REF)) known = false;
            s32 next = -1;
            try {
                Reader r = block(c);
                next = r.s32_();
                if (!known) { m.anim_unparsed++; c = next; continue; }
                a.flags = r.u16_();
                a.frequency = r.f32_();
                a.phase = r.f32_();
                a.start = r.f32_();
                a.stop = r.f32_();
                r.s32_();  // target
                s32 interp = r.s32_();
                if (a.source != NifShaderAnim::ALPHA_TEST_REF) a.variable = r.u32_();
                check_consumed(r, c);
                const bool want_nz = a.source == NifShaderAnim::EFFECT_FLOAT && a.variable == 5; // alpha: avoid constant-0 mIdle hiding cast-only shapes (WardShield, BrightGlow)
                const SeqBind *sb = pick_seq_bind(c, want_nz);
                if (sb && (!valid(interp) || type(interp).compare(0, 8, "NiBlend") == 0 ||
                           (a.flags & 0x20u))) {  // manager controlled: the sequence drives it
                    interp = sb->interp;
                    a.sequence = sb->name;
                    a.flags = (u16)((a.flags & ~6u) | ((sb->cycle & 3u) << 1));
                    a.frequency = sb->frequency;
                    a.phase = 0;
                    a.start = sb->start;
                    a.stop = sb->stop;
                }
                if (valid(interp)) read_anim_interpolator(interp, a);
                m.anims.push_back(std::move(a));
            } catch (const std::exception &) {
                m.anim_unparsed++;
            }
            c = next;
        }
    }

    void read_anim_interpolator(s32 interp, NifShaderAnim &a) {
        a.interp_type = type(interp);
        const bool want_float = a.ncomp == 1;
        if (a.interp_type != (want_float ? "NiFloatInterpolator" : "NiPoint3Interpolator")) return;
        Reader r = block(interp);
        for (u32 k = 0; k < a.ncomp; k++) a.value[k] = r.f32_();
        s32 data = r.s32_();
        check_consumed(r, interp);
        if (!valid(data) || type(data) != (want_float ? "NiFloatData" : "NiPosData")) return;
        Reader dr = block(data);
        u32 n = dr.u32_();
        if (n == 0) return;
        if (n > 4096) throw ParseError("bad key count");
        a.key_type = dr.u32_();
        if (a.key_type < 1 || a.key_type > 5 || a.key_type == 4) { a.key_type = 0; return; }
        const u32 kf = a.key_floats();
        a.keys.resize((size_t)n * kf);
        dr.bytes(a.keys.data(), a.keys.size() * 4);
        a.key_count = n;
        check_consumed(dr, data);
    }

    void read_material(s32 shader, s32 alpha, NifMaterial &m) {
        if (valid(shader)) {
            const std::string &t = type(shader);
            m.shader_block = t;
            Reader r = block(shader);
            AVObject net;
            if (t == "BSLightingShaderProperty") {
                m.kind = NifMaterial::LIGHTING;
                m.shader_type = r.u32_();
                read_net(r, net);
                m.has_controller = net.controller >= 0;
                read_shader_controllers(net.controller, m, false);
                m.flags1 = r.u32_();
                m.flags2 = r.u32_();
                m.uv_offset[0] = r.f32_(); m.uv_offset[1] = r.f32_();
                m.uv_scale[0] = r.f32_(); m.uv_scale[1] = r.f32_();
                s32 ts = r.s32_();
                for (f32 &v : m.emissive) v = r.f32_();
                m.emissive_mult = r.f32_();
                m.clamp_mode = r.u32_();
                m.alpha = r.f32_();
                m.refraction_strength = r.f32_();
                m.glossiness = r.f32_();
                for (f32 &v : m.specular) v = r.f32_();
                m.specular_strength = r.f32_();
                m.lighting_effect[0] = r.f32_();
                m.lighting_effect[1] = r.f32_();
                switch (m.shader_type) {  // type-specific trailing fields (nif.xml, BSVER 83)
                case 1: m.env_scale = r.f32_(); break;                         // environment map scale
                case 5: case 6:                                                // skin tint / hair tint colour
                    for (f32 &v : m.tint_color) v = r.f32_();
                    m.has_tint = true;
                    break;
                case 7: m.parallax[0] = r.f32_(); m.parallax[1] = r.f32_(); break;  // max passes, scale
                case 11:                                                       // multi-layer parallax
                    for (f32 &v : m.parallax) v = r.f32_();
                    m.env_scale = r.f32_();
                    break;
                case 14: for (f32 &v : m.sparkle) v = r.f32_(); break;         // sparkle snow parameters
                case 16:                                                       // eye envmap
                    m.env_scale = r.f32_();
                    for (f32 &v : m.eye_center) v = r.f32_();
                    break;
                default: break;
                }
                check_consumed(r, shader);
                if (valid(ts) && type(ts) == "BSShaderTextureSet") {
                    Reader tr = block(ts);
                    u32 n = tr.u32_();
                    for (u32 i = 0; i < n; i++) {
                        std::string s = sized_string(tr);
                        if (i < 9) m.textures[i] = tex_clean(s);
                    }
                }
            } else if (t == "BSEffectShaderProperty") {
                m.kind = NifMaterial::EFFECT;
                read_net(r, net);
                m.has_controller = net.controller >= 0;
                read_shader_controllers(net.controller, m, false);
                m.flags1 = r.u32_();
                m.flags2 = r.u32_();
                m.uv_offset[0] = r.f32_(); m.uv_offset[1] = r.f32_();
                m.uv_scale[0] = r.f32_(); m.uv_scale[1] = r.f32_();
                m.effect_source = tex_clean(sized_string(r));
                m.clamp_mode = r.u8_();
                m.effect_lighting_influence = r.u8_();
                m.effect_env_min_lod = r.u8_();
                r.u8_();         // unknown
                for (f32 &v : m.effect_falloff) v = r.f32_();
                for (f32 &v : m.effect_emissive) v = r.f32_();
                m.emissive_mult = r.f32_();
                m.effect_soft_depth = r.f32_();
                m.effect_greyscale = tex_clean(sized_string(r));
                check_consumed(r, shader);
            } else if (t == "BSSkyShaderProperty") {
                // NiObjectNET, flags1, flags2, uv offset, uv scale, source texture (sized string), sky object type
                m.kind = NifMaterial::OTHER;
                read_net(r, net);
                m.has_controller = net.controller >= 0;
                m.flags1 = r.u32_();
                m.flags2 = r.u32_();
                m.uv_offset[0] = r.f32_(); m.uv_offset[1] = r.f32_();
                m.uv_scale[0] = r.f32_(); m.uv_scale[1] = r.f32_();
                m.sky_source = sized_string(r);
                m.sky_object_type = r.u32_();
                check_consumed(r, shader);
            } else {
                m.kind = NifMaterial::OTHER;
            }
        }
        if (valid(alpha) && type(alpha) == "NiAlphaProperty") {
            Reader r = block(alpha);
            AVObject net;
            read_net(r, net);
            m.has_alpha_prop = true;
            if (net.controller >= 0) read_shader_controllers(net.controller, m, true);
            m.alpha_flags = r.u16_();
            m.alpha_threshold = r.u8_();
            check_consumed(r, alpha);
        }
    }
};

}  // namespace

bool nif_parse(const u8 *data, size_t size, NifFile &out, std::string &err) {
    return nif_parse(data, size, NifParseOptions(), out, err);
}

bool nif_parse(const u8 *data, size_t size, const NifParseOptions &opt, NifFile &out, std::string &err) {
    out = NifFile();
    try {
        Parser p(data, size, opt, out);
        p.run();
    } catch (const std::exception &e) {
        err = e.what();
        return false;
    }
    return true;
}

}  // namespace oska
