// NAVM / NAVI / FURN -> per-cell navigation payloads. See navmesh_convert.h and shared/include/osk/navmesh.h.
//
// NVNM layout (Skyrim LE, version 12; verified on Skyrim.esm by the parse-consumes-exactly check in this file):
//   u32 version, u32 crc, u32 parent world (file-local form id)
//   world != 0: s16 grid y, s16 grid x        world == 0: u32 parent cell
//   u32 nverts, f32[3] * nverts
//   u32 ntris, { s16 v[3], s16 e[3], u16 flags, u16 cover } * ntris      (edge i = v[i] -> v[(i+1)%3])
//       flags bit i set: e[i] indexes the edge-link array instead of a triangle
//   u32 nlinks, { u32 type, u32 navm (file-local), s16 tri } * nlinks     (10 B)
//   u32 ndoors, { s16 tri, u32 unknown, u32 door ref (file-local) } * ndoors  (10 B)
//   u32 ncover, s16 * ncover
//   u32 grid divisor, f32 max x dist, f32 max y dist, f32 min[3], f32 max[3], grid cells (u32 n + s16 tris each)
#include "navmesh_convert.h"

#include "bsa.h"
#include "nif.h"

#include <osk/actors.h>
#include <osk/navmesh.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <unordered_map>

namespace osk {
namespace nav {

using esm::Record;
using esm::RecordData;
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
template <typename T> T rd(const u8 *p) { T v; std::memcpy(&v, p, sizeof v); return v; }
size_t align16(size_t v) { return (v + 15) & ~(size_t)15; }
std::string lower(std::string s) { for (auto &c : s) c = (char)std::tolower((unsigned char)c); return s; }

struct Navm : SrcNavm {
    u64 cell_key = 0;           // osk_nav_cell_key of the payload it belongs to
    u32 world = 0, cell = 0;    // payload identity
    u32 base_tri = 0, base_vert = 0;  // offsets inside the payload
};

struct CellOut {
    u32 world = 0, cell = 0;
    s16 gx = 0, gy = 0;
    std::vector<u32> navms;     // indices into the navm array
    std::vector<OskNavFurn> furn;
    std::vector<OskNavMarker> markers;
    // merged
    std::vector<f32> verts;
    std::vector<OskNavTri> tris;
    std::vector<OskNavLink> links;
    std::vector<OskNavDoor> doors;
};

}  // namespace

bool parse_nvnm(const esm::LoadOrder &lo, const Record &r, const u8 *p, u32 n, SrcNavm &m, u32 &world, u32 &cell, s16 &gx,
                s16 &gy, bool stray) {
    const u8 *e = p + n;
    auto need = [&](size_t k) { return (size_t)(e - p) >= k; };
    if (!need(12)) return false;
    u32 ver = rd<u32>(p), w = rd<u32>(p + 8);
    (void)ver;
    p += 12;
    if (!need(4)) return false;
    if (w) {
        world = lo.resolve(r.plugin, w);
        gy = rd<s16>(p);
        gx = rd<s16>(p + 2);
        cell = 0;
    } else {
        world = 0;
        cell = lo.resolve(r.plugin, rd<u32>(p));
    }
    p += 4;
    if (!need(4)) return false;
    u32 nv = rd<u32>(p); p += 4;
    if (nv > 65535u || !need((size_t)nv * 12)) return false;
    m.verts.resize((size_t)nv * 3);
    std::memcpy(m.verts.data(), p, (size_t)nv * 12);
    p += (size_t)nv * 12;
    if (!need(4)) return false;
    u32 nt = rd<u32>(p); p += 4;
    if (!need((size_t)nt * 16)) return false;
    m.tris.resize(nt);
    for (u32 i = 0; i < nt; i++, p += 16) {
        SrcTri &t = m.tris[i];
        for (int k = 0; k < 3; k++) {
            t.v[k] = rd<u16>(p + 2 * k);
            t.e[k] = rd<u16>(p + 6 + 2 * k);
            if ((u32)t.v[k] >= nv) return false;
        }
        t.flags = rd<u16>(p + 12);
        t.cover = rd<u16>(p + 14);
    }
    if (!need(4)) return false;
    u32 nl = rd<u32>(p); p += 4;
    if (!need((size_t)nl * 10)) return false;
    m.links.resize(nl);
    for (u32 i = 0; i < nl; i++, p += 10) {
        m.links[i].type = rd<u32>(p);
        m.links[i].navm = lo.resolve(r.plugin, rd<u32>(p + 4));
        m.links[i].tri = rd<u16>(p + 8);
    }
    if (!need(4)) return false;
    u32 nd = rd<u32>(p); p += 4;
    if (!need((size_t)nd * 10)) return false;
    m.doors.resize(nd);
    for (u32 i = 0; i < nd; i++, p += 10) {
        m.doors[i].tri = rd<u16>(p);
        m.doors[i].door = lo.resolve(r.plugin, rd<u32>(p + 6));
    }
    if (!need(4)) return false;
    u32 nc = rd<u32>(p); p += 4;
    if (!need((size_t)nc * 2 + 36)) return false;
    p += (size_t)nc * 2;
    u32 divisor = rd<u32>(p);
    f32 mn[3], mx[3];
    std::memcpy(mn, p + 12, 12);
    std::memcpy(mx, p + 24, 12);
    // sanity: the bounds block must enclose the vertices (catches a wrong link/door record size)
    if (divisor > 4096) return false;
    // (corners of a triangle only: 33 of Skyrim.esm's meshes, Ustengrav01's one among them, keep a corner no triangle has, far
    // off, and were left out whole; it is put on one that is used, so that it does not stretch the cell's own box)
    std::vector<u8> used(nv, 0);
    for (const auto &t : m.tris)
        for (int k = 0; k < 3; k++) used[t.v[k]] = 1;
    for (u32 i = 0; i < nv && !stray; i++) {
        if (!used[i]) {
            if (!m.tris.empty()) std::memcpy(&m.verts[i * 3], &m.verts[(size_t)m.tris[0].v[0] * 3], 12);
            continue;
        }
        for (int k = 0; k < 2; k++)
            if (m.verts[i * 3 + k] < mn[k] - 1.f || m.verts[i * 3 + k] > mx[k] + 1.f) return false;
    }
    for (const auto &t : m.tris)
        for (int k = 0; k < 3; k++)
            if ((u32)t.v[k] >= nv) return false;
    return true;
}

namespace {

// ------------------------------------------------------------------ furniture
struct FurnMarkerSrc { f32 off[3]; f32 heading; u16 type, entry; };
struct FurnBase {
    bool loaded = false, nif = false;
    u8 kind = OSK_FURN_OTHER;
    std::vector<FurnMarkerSrc> marks;
};

void nif_markers(const oska::BsaSet *bsa, const std::string &model, FurnBase &fb, Stats &st) {
    if (!bsa || model.empty()) return;
    std::vector<u8> data;
    std::string err;
    if (!bsa->extract(model, data, &err)) { st.furn_models_missing++; return; }
    oska::NifFile nf;
    if (!oska::nif_parse(data.data(), data.size(), nf, err)) { st.furn_models_missing++; return; }
    const oska::NifBlockTable &bt = nf.blocks;
    for (size_t b = 0; b < bt.type_of.size(); b++) {
        const std::string &ty = bt.type((s32)b);
        if (ty != "BSFurnitureMarkerNode" && ty != "BSFurnitureMarker") continue;
        const u8 *p = data.data() + bt.offs[b];
        u32 sz = bt.sizes[b];
        if (sz < 8) continue;
        u32 cnt = rd<u32>(p + 4);
        if (sz != 8 + cnt * 20) continue;  // Skyrim layout: offset, heading, animation type, entry properties
        for (u32 i = 0; i < cnt; i++) {
            const u8 *q = p + 8 + i * 20;
            FurnMarkerSrc m;
            std::memcpy(m.off, q, 12);
            m.heading = rd<f32>(q + 12);
            m.type = rd<u16>(q + 16);
            m.entry = rd<u16>(q + 18);
            fb.marks.push_back(m);
        }
        fb.nif = true;
    }
}

u8 classify(const std::string &text, const std::vector<FurnMarkerSrc> &marks) {
    auto has = [&](const char *s) { return text.find(s) != std::string::npos; };
    if (has("forge") && !has("workbench")) return OSK_FURN_FORGE;
    if (has("anvil")) return OSK_FURN_ANVIL;
    if (has("sharpening") || has("grindstone") || has("grindingwheel")) return OSK_FURN_GRINDSTONE;
    if (has("woodchop") || has("chopping") || has("choppingblock")) return OSK_FURN_CHOP;
    if (has("tanning")) return OSK_FURN_TANNING;
    if (has("cookpot") || has("cooking") || has("spit")) return OSK_FURN_COOK;
    if (has("alchemy")) return OSK_FURN_ALCHEMY;
    if (has("enchant")) return OSK_FURN_ENCHANT;
    if (has("workbench") || has("smelter")) return OSK_FURN_WORKBENCH;
    if (has("bedroll") || has("hay") || has("sleepingbag")) return OSK_FURN_BEDROLL;
    if (has("bed")) return OSK_FURN_BED;
    if (has("bench")) return OSK_FURN_BENCH;
    if (has("chair") || has("stool") || has("throne")) return OSK_FURN_CHAIR;
    if (has("lean") || has("rail")) return OSK_FURN_LEAN;
    int sit = 0, sleep = 0, lean = 0;
    for (const auto &m : marks) { sit += m.type == OSK_FURN_MARK_SIT; sleep += m.type == OSK_FURN_MARK_SLEEP; lean += m.type == OSK_FURN_MARK_LEAN; }
    if (sleep) return OSK_FURN_BED;
    if (sit) return sit > 1 ? OSK_FURN_BENCH : OSK_FURN_CHAIR;
    if (lean) return OSK_FURN_LEAN;
    return OSK_FURN_OTHER;
}

// R = Rx(-rx) Ry(-ry) Rz(-rz) (B2 REFR convention, world_FORMAT_NOTES.md), applied to a local vector.
void refr_rotate(const f32 rot[3], const f32 v[3], f32 o[3]) {
    f32 cx = std::cos(-rot[0]), sx = std::sin(-rot[0]), cy = std::cos(-rot[1]), sy = std::sin(-rot[1]);
    f32 cz = std::cos(-rot[2]), sz = std::sin(-rot[2]);
    // z rotation
    f32 a[3] = {cz * v[0] - sz * v[1], sz * v[0] + cz * v[1], v[2]};
    // y rotation
    f32 b[3] = {cy * a[0] + sy * a[2], a[1], -sy * a[0] + cy * a[2]};
    // x rotation
    o[0] = b[0];
    o[1] = cx * b[1] - sx * b[2];
    o[2] = sx * b[1] + cx * b[2];
}

// Point -> triangle of a merged cell: containing triangle (XY) with the closest Z, else nearest centroid < 160 u.
u32 find_tri(const CellOut &c, const f32 p[3]) {
    u32 best = OSK_NAV_NONE;
    f32 best_d = 1e30f;
    for (u32 i = 0; i < c.tris.size(); i++) {
        const OskNavTri &t = c.tris[i];
        const f32 *a = &c.verts[t.v[0] * 3], *b = &c.verts[t.v[1] * 3], *d = &c.verts[t.v[2] * 3];
        f32 d0 = (b[0] - a[0]) * (p[1] - a[1]) - (b[1] - a[1]) * (p[0] - a[0]);
        f32 d1 = (d[0] - b[0]) * (p[1] - b[1]) - (d[1] - b[1]) * (p[0] - b[0]);
        f32 d2 = (a[0] - d[0]) * (p[1] - d[1]) - (a[1] - d[1]) * (p[0] - d[0]);
        f32 cz = (a[2] + b[2] + d[2]) / 3.f;
        if ((d0 >= 0 && d1 >= 0 && d2 >= 0) || (d0 <= 0 && d1 <= 0 && d2 <= 0)) {
            f32 dz = std::fabs(cz - p[2]);
            if (dz < 160.f && dz < best_d) { best_d = dz; best = i; }
        }
    }
    if (best != OSK_NAV_NONE) return best;
    best_d = 160.f * 160.f;
    for (u32 i = 0; i < c.tris.size(); i++) {
        const OskNavTri &t = c.tris[i];
        f32 cx = 0, cy = 0, cz = 0;
        for (int k = 0; k < 3; k++) { cx += c.verts[t.v[k] * 3]; cy += c.verts[t.v[k] * 3 + 1]; cz += c.verts[t.v[k] * 3 + 2]; }
        cx /= 3.f; cy /= 3.f; cz /= 3.f;
        f32 d2 = (cx - p[0]) * (cx - p[0]) + (cy - p[1]) * (cy - p[1]) + 4.f * (cz - p[2]) * (cz - p[2]);
        if (d2 < best_d) { best_d = d2; best = i; }
    }
    return best;
}

int on_mesh(const CellOut &c, const f32 p[3]) {
    for (const auto &t : c.tris) {
        const f32 *a = &c.verts[t.v[0] * 3], *b = &c.verts[t.v[1] * 3], *d = &c.verts[t.v[2] * 3];
        f32 d0 = (b[0] - a[0]) * (p[1] - a[1]) - (b[1] - a[1]) * (p[0] - a[0]);
        f32 d1 = (d[0] - b[0]) * (p[1] - b[1]) - (d[1] - b[1]) * (p[0] - b[0]);
        f32 d2 = (a[0] - d[0]) * (p[1] - d[1]) - (a[1] - d[1]) * (p[0] - d[0]);
        f32 cz = (a[2] + b[2] + d[2]) / 3.f;
        if (((d0 >= 0 && d1 >= 0 && d2 >= 0) || (d0 <= 0 && d1 <= 0 && d2 <= 0)) && std::fabs(cz - p[2]) < 96.f) return 1;
    }
    return 0;
}

}  // namespace

bool convert(const esm::LoadOrder &lo, const Options &opt, std::vector<Payload> &out, Stats &st, std::string &rep,
             std::string *err) {
    // ---- selected cells
    std::map<u64, CellOut> cells;       // by payload key
    std::unordered_map<u32, u64> cell_of_form;  // CELL form -> payload key (exteriors: the grid cell)
    struct WSel { u32 form; WorldRange r; u32 persistent = 0; };
    std::vector<WSel> wsel;
    for (const auto &w : opt.worlds) {
        const Record *wr = lo.find_by_editor_id(tag("WRLD"), w.edid);
        if (!wr) { appendf(rep, "world %s not found\n", w.edid.c_str()); continue; }
        wsel.push_back({wr->form_id, w});
    }
    auto world_sel = [&](u32 world) -> const WSel * {
        for (const auto &w : wsel) if (w.form == world) return &w;
        return nullptr;
    };
    auto ext_key = [&](u32 world, s32 gx, s32 gy) -> u64 {
        const WSel *w = world_sel(world);
        if (!w || gx < w->r.min_x || gx > w->r.max_x || gy < w->r.min_y || gy > w->r.max_y) return 0;
        u64 k = osk_nav_cell_key(world, osk_rec_grid_key(gx, gy));
        CellOut &c = cells[k];
        c.world = world;
        c.cell = osk_rec_grid_key(gx, gy);
        c.gx = (s16)gx;
        c.gy = (s16)gy;
        return k;
    };
    std::set<u32> interior_set(opt.interior_cells.begin(), opt.interior_cells.end());
    for (const auto &r : lo.records()) {
        if (r.type != tag("CELL") || lo.winner(r.form_id) != &r) continue;
        if (r.parent_world) {
            if (!world_sel(r.parent_world)) continue;
            RecordData d;
            if (!lo.read(r, d)) continue;
            s32 xy[2];
            if (d.get(tag("XCLC"), xy)) {
                u64 k = ext_key(r.parent_world, xy[0], xy[1]);
                if (k) cell_of_form[r.form_id] = k;
            }
        } else if (interior_set.count(r.form_id)) {
            u64 k = osk_nav_cell_key(0, r.form_id);
            CellOut &c = cells[k];
            c.world = 0;
            c.cell = r.form_id;
            cell_of_form[r.form_id] = k;
        }
    }
    // ---- interiors reachable through teleport doors from the selected cells (houses, inns, shops: where scheduled
    // NPCs go), two hops (basements, upper floors)
    if (opt.door_interiors) {
        std::unordered_map<u32, u32> door_dest;  // door ref -> destination door ref
        std::vector<std::pair<u32, u32>> doors;  // (door ref, its cell or 0 for exterior-by-grid)
        for (const auto &r : lo.records()) {
            if (r.type != tag("REFR") || lo.winner(r.form_id) != &r || r.deleted()) continue;
            RecordData d;
            if (!lo.read(r, d)) continue;
            const auto *x = d.find(tag("XTEL"));
            if (!x || x->size < 4) continue;
            door_dest[r.form_id] = lo.resolve(r.plugin, rd<u32>(x->data));
        }
        auto door_cell_selected = [&](const Record &r) -> bool {
            if (r.parent_world) {
                RecordData d;
                f32 dd[6];
                if (!lo.read(r, d) || !d.get(tag("DATA"), dd)) return false;
                const WSel *w = world_sel(r.parent_world);
                s32 gx = (s32)std::floor(dd[0] / OSK_CELL_SIZE), gy = (s32)std::floor(dd[1] / OSK_CELL_SIZE);
                return w && gx >= w->r.min_x && gx <= w->r.max_x && gy >= w->r.min_y && gy <= w->r.max_y;
            }
            return interior_set.count(r.parent_cell) != 0;
        };
        int added = 0;
        for (int hop = 0; hop < 2; hop++) {
            std::vector<u32> add;
            for (const auto &kv : door_dest) {
                const Record *src = lo.winner(kv.first), *dst = lo.winner(kv.second);
                if (!src || !dst || dst->parent_world || !dst->parent_cell || interior_set.count(dst->parent_cell)) continue;
                if (door_cell_selected(*src)) add.push_back(dst->parent_cell);
            }
            for (u32 c : add)
                if (interior_set.insert(c).second) {
                    u64 k = osk_nav_cell_key(0, c);
                    CellOut &co = cells[k];
                    co.world = 0;
                    co.cell = c;
                    cell_of_form[c] = k;
                    added++;
                }
        }
        appendf(rep, "interiors added through doors from the selected cells (2 hops): %d (total interiors %zu)\n", added,
                interior_set.size());
    }
    // ---- NAVM
    std::vector<Navm> navms;
    std::unordered_map<u32, u32> navm_index;
    for (const auto &r : lo.records()) {
        if (r.type != tag("NAVM") || lo.winner(r.form_id) != &r || r.deleted()) continue;
        RecordData d;
        if (!lo.read(r, d)) continue;
        const auto *s = d.find(tag("NVNM"));
        if (!s) continue;
        Navm m;
        m.form = r.form_id;
        u32 world = 0, cell = 0;
        s16 gx = 0, gy = 0;
        u64 key = 0;
        // cheap pre-filter on the header before the full parse
        if (s->size < 16) continue;
        u32 w = rd<u32>(s->data + 8);
        if (w) {
            u32 wf = lo.resolve(r.plugin, w);
            if (!world_sel(wf)) continue;
            key = ext_key(wf, rd<s16>(s->data + 14), rd<s16>(s->data + 12));
        } else {
            auto it = cell_of_form.find(lo.resolve(r.plugin, rd<u32>(s->data + 12)));
            if (it == cell_of_form.end()) continue;
            key = it->second;
        }
        if (!key) continue;
        if (!parse_nvnm(lo, r, s->data, s->size, m, world, cell, gx, gy)) { st.navm_parse_fail++; continue; }
        m.cell_key = key;
        navm_index[m.form] = (u32)navms.size();
        cells[key].navms.push_back((u32)navms.size());
        navms.push_back(std::move(m));
    }
    st.navms = (int)navms.size();
    // ---- merge per cell (vertices + triangles), then resolve neighbours / links
    for (auto &kv : cells) {
        CellOut &c = kv.second;
        for (u32 ni : c.navms) {
            Navm &m = navms[ni];
            m.base_vert = (u32)(c.verts.size() / 3);
            m.base_tri = (u32)c.tris.size();
            if (m.base_vert + (u32)(m.verts.size() / 3) > 65535u) {
                if (err) *err = "cell with more than 65535 navmesh vertices";
                return false;
            }
            c.verts.insert(c.verts.end(), m.verts.begin(), m.verts.end());
            for (const auto &t : m.tris) {
                OskNavTri o{};
                for (int k = 0; k < 3; k++) {
                    u32 vi = m.base_vert + (u32)t.v[k];
                    if (vi >= c.verts.size() / 3 || vi > 65535u) {
                        if (err) *err = "navmesh vertex index out of range";
                        return false;
                    }
                    o.v[k] = (u16)vi;
                }
                o.flags = t.flags;
                c.tris.push_back(o);
            }
        }
        if (c.verts.size() / 3 > 65535) {
            if (err) *err = "cell with more than 65535 navmesh vertices";
            return false;
        }
    }
    for (auto &kv : cells) {
        CellOut &c = kv.second;
        for (u32 ni : c.navms) {
            const Navm &m = navms[ni];
            for (u32 i = 0; i < m.tris.size(); i++) {
                const SrcTri &t = m.tris[i];
                OskNavTri &o = c.tris[m.base_tri + i];
                for (int k = 0; k < 3; k++) {
                    o.n[k] = -1;
                    if (t.e[k] == 0xFFFFu) continue;
                    if (!(t.flags & (1u << k))) {
                        if ((u32)t.e[k] < m.tris.size()) { o.n[k] = (s32)(m.base_tri + (u32)t.e[k]); st.links_internal++; }
                        continue;
                    }
                    if ((u32)t.e[k] >= m.links.size()) continue;
                    const SrcLink &L = m.links[(u32)t.e[k]];
                    auto it = navm_index.find(L.navm);
                    if (it != navm_index.end() && navms[it->second].cell_key == kv.first) { // same cell: plain neighbour
                        const Navm &tm = navms[it->second];
                        if (L.tri != 0xFFFFu && (u32)L.tri < tm.tris.size()) { o.n[k] = (s32)(tm.base_tri + (u32)L.tri); st.links_internal++; }
                        continue;
                    }
                    OskNavLink l{};
                    l.target_navm = L.navm;
                    l.src_tri = m.base_tri + i;
                    l.src_edge = (u8)k;
                    l.type = (u8)L.type;
                    l.target_tri = OSK_NAV_NONE;
                    if (it != navm_index.end() && L.tri != 0xFFFFu && (u32)L.tri < navms[it->second].tris.size()) {
                        const Navm &tm = navms[it->second];
                        const CellOut &tc = cells[tm.cell_key];
                        l.target_world = tc.world;
                        l.target_cell = tc.cell;
                        l.target_tri = tm.base_tri + (u32)L.tri;
                        st.links_external++;
                    } else {
                        st.links_unresolved++;
                    }
                    o.n[k] = -2 - (s32)c.links.size();
                    c.links.push_back(l);
                }
            }
            for (const auto &dd : m.doors)
                if (dd.tri != 0xFFFFu && (u32)dd.tri < m.tris.size()) c.doors.push_back({dd.door, m.base_tri + (u32)dd.tri});
        }
        st.doors += (int)c.doors.size();
    }
    // ---- furniture refs
    std::unordered_map<u32, FurnBase> bases;
    std::string bases_rep;
    std::unordered_map<u32, std::string> kw_edid;
    auto keyword_text = [&](u32 kw) -> std::string {
        auto it = kw_edid.find(kw);
        if (it != kw_edid.end()) return it->second;
        std::string s;
        if (const Record *kr = lo.winner(kw)) { RecordData kd; if (lo.read(*kr, kd)) s = lower(kd.zstring(tag("EDID"))); }
        kw_edid[kw] = s;
        return s;
    };
    auto base_of = [&](u32 form) -> FurnBase * {
        auto it = bases.find(form);
        if (it != bases.end()) return it->second.loaded ? &it->second : nullptr;
        FurnBase &fb = bases[form];
        const Record *br = lo.winner(form);
        if (!br || br->type != tag("FURN")) return nullptr;
        RecordData d;
        if (!lo.read(*br, d)) return nullptr;
        std::string model = esm::normalize_asset_path(d.zstring(tag("MODL")), "meshes/");
        nif_markers(opt.meshes, model, fb, st);
        std::string text = lower(d.zstring(tag("EDID"))) + " " + lower(model);
        if (const auto *k = d.find(tag("KWDA")))
            for (u32 i = 0; i + 4 <= k->size; i += 4) text += " " + keyword_text(lo.resolve(br->plugin, rd<u32>(k->data + i)));
        fb.kind = classify(text, fb.marks);
        fb.loaded = true;
        {
            std::string mk;
            for (const auto &m : fb.marks) appendf(mk, " [%.0f %.0f %.0f h%.2f t%u e%u]", m.off[0], m.off[1], m.off[2], m.heading, m.type, m.entry);
            char hd[32];
            std::snprintf(hd, sizeof hd, "  %08X kind %2u ", form, fb.kind);
            bases_rep += hd + text + " |" + mk + "\n";
        }
        return &fb;
    };
    for (const auto &r : lo.records()) {
        if (r.type != tag("REFR") || lo.winner(r.form_id) != &r || r.deleted()) continue;
        RecordData d;
        if (!lo.read(r, d)) continue;
        u32 name = 0;
        if (!d.get(tag("NAME"), name)) continue;
        u32 base = lo.resolve(r.plugin, name);
        const Record *br = lo.winner(base);
        if (!br || br->type != tag("FURN")) continue;
        f32 data[6];
        if (!d.get(tag("DATA"), data)) continue;
        u64 key = 0;
        if (r.parent_world) {
            key = ext_key(r.parent_world, (s32)std::floor(data[0] / OSK_CELL_SIZE), (s32)std::floor(data[1] / OSK_CELL_SIZE));
        } else {
            auto it = cell_of_form.find(r.parent_cell);
            if (it != cell_of_form.end()) key = it->second;
        }
        if (!key) continue;
        FurnBase *fb = base_of(base);
        if (!fb) continue;
        f32 scale = 1.f;
        d.get(tag("XSCL"), scale);
        CellOut &c = cells[key];
        OskNavFurn f{};
        f.ref = r.form_id;
        f.base = base;
        std::memcpy(f.pos, data, 12);
        f.heading = data[5];
        f.kind = fb->kind;
        u32 own = 0;
        if (d.get(tag("XOWN"), own)) { f.owner = lo.resolve(r.plugin, own); f.flags |= OSK_FURNF_OWNED; }
        if (r.flags & esm::REC_INITIALLY_DISABLED) f.flags |= OSK_FURNF_DISABLED;
        if (fb->nif) f.flags |= OSK_FURNF_NIF_MARKERS;
        f.marker_first = (u16)c.markers.size();
        std::vector<FurnMarkerSrc> marks = fb->marks;
        if (marks.empty()) {  // work stations without NIF markers: stand in front of the object
            FurnMarkerSrc m{{0.f, 0.f, 0.f}, 0.f, 0, OSK_FURN_ENTRY_FRONT};
            marks.push_back(m);
            st.furn_synth++;
        } else {
            st.furn_nif++;
        }
        for (const auto &m : marks) {
            if (c.markers.size() >= 65535 || f.marker_count == 255) break;
            OskNavMarker om{};
            f32 off[3] = {m.off[0] * scale, m.off[1] * scale, m.off[2] * scale}, w[3];
            refr_rotate(data + 3, off, w);
            for (int k = 0; k < 3; k++) om.pos[k] = data[k] + w[k];
            om.heading = data[5] + m.heading;  // see the convention check below
            om.type = m.type;
            om.entry = m.entry ? m.entry : (u16)OSK_FURN_ENTRY_FRONT;
            om.tri = OSK_NAV_NONE;
            c.markers.push_back(om);
            f.marker_count++;
            st.furn_markers++;
        }
        c.furn.push_back(f);
        st.furn_refs++;
        st.kind_count[f.kind & 15]++;
    }
    // ---- marker triangles + heading convention check
    for (auto &kv : cells) {
        CellOut &c = kv.second;
        if (c.tris.empty()) { st.furn_no_tri += (int)c.markers.size(); continue; }
        for (auto &m : c.markers) {
            m.tri = find_tri(c, m.pos);
            if (m.tri == OSK_NAV_NONE) st.furn_no_tri++;
            if (m.type == OSK_FURN_MARK_SIT && (m.entry & OSK_FURN_ENTRY_FRONT)) {
                for (int conv = 0; conv < 2; conv++) {  // 0: facing (sin h, cos h); 1: opposite
                    f32 s = conv ? -1.f : 1.f;
                    f32 p[3] = {m.pos[0] + s * std::sin(m.heading) * 64.f, m.pos[1] + s * std::cos(m.heading) * 64.f, m.pos[2]};
                    st.heading_front_on_mesh[conv] += on_mesh(c, p);
                }
                {   // alternative composition: ref heading - marker heading
                    const OskNavFurn *owner = nullptr;
                    for (const auto &f : c.furn) if (&m - c.markers.data() >= f.marker_first && &m - c.markers.data() < f.marker_first + f.marker_count) owner = &f;
                    f32 h = owner ? 2.f * owner->heading - m.heading : m.heading;
                    f32 p[3] = {m.pos[0] + std::sin(h) * 64.f, m.pos[1] + std::cos(h) * 64.f, m.pos[2]};
                    st.heading_alt_on_mesh += on_mesh(c, p);
                }
            }
        }
    }
    // ---- payloads
    for (auto &kv : cells) {
        CellOut &c = kv.second;
        if (c.tris.empty() && c.furn.empty()) continue;
        OskNavHeader h{};
        h.magic = OSK_NAV_MAGIC;
        h.version = OSK_NAV_VERSION;
        h.world = c.world;
        h.cell = c.cell;
        h.grid_x = c.gx;
        h.grid_y = c.gy;
        h.mesh_count = (u32)c.navms.size();
        h.vert_count = (u32)(c.verts.size() / 3);
        h.tri_count = (u32)c.tris.size();
        h.link_count = (u32)c.links.size();
        h.door_count = (u32)c.doors.size();
        h.furn_count = (u32)c.furn.size();
        h.marker_count = (u32)c.markers.size();
        f32 mn[3] = {1e30f, 1e30f, 1e30f}, mx[3] = {-1e30f, -1e30f, -1e30f};
        for (size_t i = 0; i < c.verts.size(); i++) { int k = (int)(i % 3); mn[k] = std::min(mn[k], c.verts[i]); mx[k] = std::max(mx[k], c.verts[i]); }
        for (const auto &m : c.markers) for (int k = 0; k < 3; k++) { mn[k] = std::min(mn[k], m.pos[k]); mx[k] = std::max(mx[k], m.pos[k]); }
        std::memcpy(h.bmin, mn, 12);
        std::memcpy(h.bmax, mx, 12);
        h.grid_cell = 256.f;
        u32 gw = c.tris.empty() ? 0 : (u32)std::ceil(std::max(0.f, mx[0] - mn[0]) / h.grid_cell) + 1;
        u32 gh = c.tris.empty() ? 0 : (u32)std::ceil(std::max(0.f, mx[1] - mn[1]) / h.grid_cell) + 1;
        if (gw > 512 || gh > 512) {
            gw = std::min(gw, 512u);
            gh = std::min(gh, 512u);
            f32 cx = gw > 1 ? (mx[0] - mn[0]) / (f32)(gw - 1) : 0.f;
            f32 cy = gh > 1 ? (mx[1] - mn[1]) / (f32)(gh - 1) : 0.f;
            h.grid_cell = std::max(cx, cy) + 1.f;
        }
        h.grid_w = (u16)gw;
        h.grid_h = (u16)gh;
        std::vector<std::vector<u32>> buckets((size_t)gw * gh);
        for (u32 i = 0; i < c.tris.size(); i++) {
            f32 tmn[2] = {1e30f, 1e30f}, tmx[2] = {-1e30f, -1e30f};
            for (int k = 0; k < 3; k++)
                for (int j = 0; j < 2; j++) { f32 v = c.verts[c.tris[i].v[k] * 3 + j]; tmn[j] = std::min(tmn[j], v); tmx[j] = std::max(tmx[j], v); }
            u32 x0 = (u32)((tmn[0] - mn[0]) / h.grid_cell), x1 = (u32)((tmx[0] - mn[0]) / h.grid_cell);
            u32 y0 = (u32)((tmn[1] - mn[1]) / h.grid_cell), y1 = (u32)((tmx[1] - mn[1]) / h.grid_cell);
            for (u32 y = y0; y <= y1 && y < gh; y++)
                for (u32 x = x0; x <= x1 && x < gw; x++) buckets[(size_t)y * gw + x].push_back(i);
        }
        std::vector<u32> gcells, gtris;
        if (gw) {
            gcells.push_back(0);
            for (auto &b : buckets) { gtris.insert(gtris.end(), b.begin(), b.end()); gcells.push_back((u32)gtris.size()); }
        }
        h.grid_tri_count = (u32)gtris.size();
        std::vector<OskNavMeshInfo> infos;
        for (u32 ni : c.navms) {
            const Navm &m = navms[ni];
            infos.push_back({m.form, m.base_tri, (u32)m.tris.size(), m.base_vert, (u32)(m.verts.size() / 3), 0});
        }
        size_t off = align16(sizeof h);
        auto place = [&](u32 &field, size_t bytes) { field = (u32)off; off = align16(off + bytes); };
        place(h.meshes_offset, infos.size() * sizeof(OskNavMeshInfo));
        place(h.verts_offset, c.verts.size() * 4);
        place(h.tris_offset, c.tris.size() * sizeof(OskNavTri));
        place(h.links_offset, c.links.size() * sizeof(OskNavLink));
        place(h.doors_offset, c.doors.size() * sizeof(OskNavDoor));
        place(h.furn_offset, c.furn.size() * sizeof(OskNavFurn));
        place(h.markers_offset, c.markers.size() * sizeof(OskNavMarker));
        place(h.grid_offset, gcells.size() * 4);
        place(h.grid_tris_offset, gtris.size() * 4);
        Payload p;
        p.key = kv.first;
        char nm[96];
        if (c.world) std::snprintf(nm, sizeof nm, "nav:%08x:%d,%d", c.world, c.gx, c.gy);
        else std::snprintf(nm, sizeof nm, "nav:interior:%08x", c.cell);
        p.name = nm;
        p.bytes.assign(off, 0);
        auto put = [&](u32 o, const void *src, size_t n) { if (n) std::memcpy(p.bytes.data() + o, src, n); };
        put(0, &h, sizeof h);
        put(h.meshes_offset, infos.data(), infos.size() * sizeof(OskNavMeshInfo));
        put(h.verts_offset, c.verts.data(), c.verts.size() * 4);
        put(h.tris_offset, c.tris.data(), c.tris.size() * sizeof(OskNavTri));
        put(h.links_offset, c.links.data(), c.links.size() * sizeof(OskNavLink));
        put(h.doors_offset, c.doors.data(), c.doors.size() * sizeof(OskNavDoor));
        put(h.furn_offset, c.furn.data(), c.furn.size() * sizeof(OskNavFurn));
        put(h.markers_offset, c.markers.data(), c.markers.size() * sizeof(OskNavMarker));
        put(h.grid_offset, gcells.data(), gcells.size() * 4);
        put(h.grid_tris_offset, gtris.data(), gtris.size() * 4);
        st.cells++;
        st.tris += (int)c.tris.size();
        st.verts += (int)(c.verts.size() / 3);
        st.bytes += p.bytes.size();
        out.push_back(std::move(p));
    }
    // ---- NAVI (navmesh info map): count entries for the report
    for (const auto &r : lo.records()) {
        if (r.type != tag("NAVI") || lo.winner(r.form_id) != &r) continue;
        RecordData d;
        if (!lo.read(r, d)) continue;
        for (const auto &s : d.subs()) st.navi_entries += s.type == tag("NVMI");
    }
    static const char *kKind[] = {"other", "chair", "bench", "bed", "bedroll", "lean", "forge", "anvil", "grindstone",
                                  "chop", "tanning", "cook", "alchemy", "enchant", "workbench"};
    appendf(rep, "== osk-navmesh report ==\n");
    appendf(rep, "payloads (cells): %d, NAVM converted %d (parse failures %d), triangles %d, vertices %d, %zu KB\n", st.cells,
            st.navms, st.navm_parse_fail, st.tris, st.verts, st.bytes >> 10);
    appendf(rep, "edges: internal %d, external links resolved %d, unresolved (target NAVM outside the converted set) %d\n",
            st.links_internal, st.links_external, st.links_unresolved);
    appendf(rep, "door triangles %d, NAVI NVMI entries %d (info only)\n", st.doors, st.navi_entries);
    appendf(rep, "furniture refs %d (markers %d; NIF markers %d refs, synthesised %d; FURN models missing %d), markers without a "
                 "navmesh triangle %d\n", st.furn_refs, st.furn_markers, st.furn_nif, st.furn_synth, st.furn_models_missing,
            st.furn_no_tri);
    appendf(rep, "sit markers with the front entry point on the navmesh: facing (sin h, cos h) %d, opposite %d\n",
            st.heading_front_on_mesh[0], st.heading_front_on_mesh[1]);
    appendf(rep, "  (alternative ref heading - marker heading: %d)\n", st.heading_alt_on_mesh);
    appendf(rep, "kinds:");
    for (int k = 0; k < OSK_FURN_KIND_COUNT; k++) appendf(rep, " %s %d", kKind[k], st.kind_count[k]);
    appendf(rep, "\n");
    rep += "furniture bases (form, kind, classification text | NIF markers [offset heading type entry]):\n" + bases_rep;
    return true;
}

}  // namespace nav
}  // namespace osk
