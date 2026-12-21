// Worldspace conversion: CELL/REFR/LAND of one WRLD -> OSKW + OSKC + OSKL payloads. See world_convert.h.
#include "world_convert.h"

#include "cell_build.h"
#include "landscape_convert.h"
#include "terrain_convert.h"
#include "world_math.h"

#include <osk/hash.h>
#include <osk/mesh.h>
#include <osk/pak.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstddef>
#include <cstring>
#include <unordered_map>

namespace osk {
namespace world {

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

std::string lower(std::string s) {
    for (auto &c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

size_t align_up(size_t v, size_t a) { return (v + a - 1) & ~(a - 1); }

using cell::BaseInfo;
using cell::RefOut;
using cell::BK_MARKER;
using cell::BK_RENDER;
using cell::BK_UNKNOWN;
using cell::BK_NOMODEL_SKIP;

struct MapMarker {
    u32 form_id;
    std::string name;
    f32 pos[3];
    int gx, gy;
    u8 type;
};

struct CellInfo {
    const Record *rec = nullptr;
    u32 form_id = 0;
    int gx = 0, gy = 0;
    u16 data_flags = 0;
    std::string edid, name;
    f32 water = 0;
    bool has_water_height = false;
    u32 xcwt = 0;  // [B6] CELL XCWT water type
    u8 ambient[4] = {}, directional[4] = {}, fog_near[4] = {}, fog_far[4] = {};
    f32 fog_near_d = 0, fog_far_d = 0;
    u32 ltmp = 0;
    const Record *land = nullptr;
};

}  // namespace

// ---------------------------------------------------------------------------------------------
bool MeshPakBounds::open(const std::string &path, std::string *err) {
    if (path.find(',') != std::string::npos) { // several paks in mount order: a later one's sphere wins (meshes_fix.osk)
        size_t at = 0;
        while (at <= path.size()) {
            size_t c = path.find(',', at);
            if (c == std::string::npos) c = path.size();
            if (c > at && !open(path.substr(at, c - at), err)) return false;
            at = c + 1;
        }
        return true;
    }
    FILE *f = std::fopen(path.c_str(), "rb");
    if (!f) { if (err) *err = "cannot open mesh pak " + path; return false; }
    OskPakHeader h{};
    if (std::fread(&h, sizeof h, 1, f) != 1 || h.magic != OSK_PAK_MAGIC) {
        std::fclose(f);
        if (err) *err = "not an OSKP: " + path;
        return false;
    }
    std::vector<OskPakEntry> toc(h.entry_count);
    std::fseek(f, (long)h.toc_offset, SEEK_SET);
    if (h.entry_count && std::fread(toc.data(), sizeof(OskPakEntry), toc.size(), f) != toc.size()) {
        std::fclose(f);
        if (err) *err = "short TOC read";
        return false;
    }
    for (const auto &e : toc) {
        if (e.type != OSK_ASSET_MESH || e.flags != 0 || e.size < sizeof(OskMeshHeader)) continue;
        OskMeshHeader mh{};
        std::fseek(f, (long)e.offset, SEEK_SET);
        if (std::fread(&mh, sizeof mh, 1, f) != 1 || mh.magic != OSK_MESH_MAGIC) continue;
        spheres_[e.key] = {mh.sphere[0], mh.sphere[1], mh.sphere[2], mh.sphere[3]};
    }
    std::fclose(f);
    std::string dir = ".";
    if (size_t sl = path.find_last_of('/'); sl != std::string::npos) dir = path.substr(0, sl);
    if (FILE *nf = std::fopen((dir + "/meshes_nonrender.txt").c_str(), "rb")) {
        char line[1024];
        while (std::fgets(line, sizeof line, nf)) {
            std::string l(line);
            while (!l.empty() && (l.back() == '\n' || l.back() == '\r')) l.pop_back();
            if (!l.empty()) nonrender_.insert(osk_path_key(l.c_str()));
        }
        std::fclose(nf);
    }
    return true;
}

bool MeshPakBounds::sphere(u64 key, f32 out[4]) const {
    auto it = spheres_.find(key);
    if (it == spheres_.end()) return false;
    for (int i = 0; i < 4; i++) out[i] = it->second[i];
    return true;
}

// ---------------------------------------------------------------------------------------------
std::vector<WorldInfo> list_worlds(const esm::LoadOrder &lo) {
    std::vector<WorldInfo> v;
    std::unordered_map<u32, size_t> idx;
    RecordData d;
    for (const Record &r : lo.records()) {
        if (r.type != tag("WRLD") || r.deleted() || lo.winner(r.form_id) != &r || !lo.read(r, d)) continue;
        WorldInfo w;
        w.form_id = r.form_id;
        w.edid = d.zstring(tag("EDID"));
        w.name = lo.lstring(r, d, tag("FULL"));
        if (const auto *s = d.find(tag("WNAM")); s && s->size >= 4) {
            u32 pl;
            std::memcpy(&pl, s->data, 4);
            w.parent = lo.resolve(r.plugin, pl);
        }
        if (const auto *s = d.find(tag("PNAM")); s && s->size >= 1) w.use_parent = (u16)(s->data[0] | (s->size >= 2 ? s->data[1] << 8 : 0));
        idx[w.form_id] = v.size();
        v.push_back(w);
    }
    for (const Record &r : lo.records()) {
        if (!r.parent_world || lo.winner(r.form_id) != &r || r.deleted()) continue;
        auto it = idx.find(r.parent_world);
        if (it == idx.end()) continue;
        WorldInfo &w = v[it->second];
        if (r.type == tag("REFR")) { w.refs++; continue; }
        if (r.type != tag("CELL") || (r.flags & esm::REC_PERSISTENT) || !lo.read(r, d)) continue;
        const auto *xclc = d.find(tag("XCLC"));
        if (!xclc || xclc->size < 8) continue;
        s32 gx, gy;
        std::memcpy(&gx, xclc->data, 4);
        std::memcpy(&gy, xclc->data + 4, 4);
        if (w.cells++ == 0) { w.min_x = w.max_x = gx; w.min_y = w.max_y = gy; }
        w.min_x = std::min(w.min_x, (int)gx); w.max_x = std::max(w.max_x, (int)gx);
        w.min_y = std::min(w.min_y, (int)gy); w.max_y = std::max(w.max_y, (int)gy);
    }
    return v;
}

// ---------------------------------------------------------------------------------------------
bool convert_world(const esm::LoadOrder &lo, const Options &opt, Result &out, std::string *err) {
    auto fail = [&](const std::string &m) { if (err) *err = m; return false; };
    out = Result();
    std::string &rep = out.report;

    const Record *wrld = lo.find_by_editor_id(tag("WRLD"), opt.world);
    if (!wrld) return fail("worldspace not found: " + opt.world);
    const u32 W = wrld->form_id;
    out.world_form_id = W;
    RecordData wd;
    if (!lo.read(*wrld, wd, err)) return false;
    f32 default_land = -2048.f, default_water = 0.f;
    if (const auto *s = wd.find(tag("DNAM")); s && s->size >= 8) {
        std::memcpy(&default_land, s->data, 4);
        std::memcpy(&default_water, s->data + 4, 4);
    }
    std::string world_edid = wd.zstring(tag("EDID"));
    // Parent worldspace (B3): WNAM parent, PNAM use-parent flags (0x01 land, 0x02 LOD, 0x04 map, 0x08 water,
    // 0x10 climate, 0x20 image space, 0x40 sky cell), DATA flags. A child world that uses the parent's land data
    // (or has no DNAM) takes the parent's default land/water heights; one that uses the parent's LOD data indexes the
    // parent's LOD blocks (meshes/terrain/<parent>/...), e.g. WhiterunWorld -> Tamriel.
    u32 parent_world = 0, lod_world = W;
    u16 use_parent = 0;
    u8 wrld_flags = 0;
    std::string lod_edid = world_edid, parent_edid;
    if (const auto *s = wd.find(tag("WNAM")); s && s->size >= 4) {
        u32 pl;
        std::memcpy(&pl, s->data, 4);
        parent_world = lo.resolve(wrld->plugin, pl);
    }
    if (const auto *s = wd.find(tag("PNAM")); s && s->size >= 1) {
        use_parent = s->data[0];
        if (s->size >= 2) use_parent |= (u16)(s->data[1] << 8);
    }
    if (const auto *s = wd.find(tag("DATA")); s && s->size >= 1) wrld_flags = s->data[0];
    // [B6] water: NAM2 default water type, NAM3 LOD water type, NAM4 LOD water height (UESP WRLD layout; NAM3/NAM4 are
    // read only if present). Use-parent water (PNAM 0x08) takes the parent's NAM2.
    u32 world_water = 0, lod_water = 0;
    f32 lod_water_height = 0;
    bool have_lod_water_height = false;
    auto read_water = [&](const RecordData &x, u16 plugin) {
        if (const auto *s = x.find(tag("NAM2")); s && s->size >= 4) { u32 v; std::memcpy(&v, s->data, 4); world_water = lo.resolve(plugin, v); }
        if (const auto *s = x.find(tag("NAM3")); s && s->size >= 4) { u32 v; std::memcpy(&v, s->data, 4); lod_water = lo.resolve(plugin, v); }
        if (const auto *s = x.find(tag("NAM4")); s && s->size >= 4) { std::memcpy(&lod_water_height, s->data, 4); have_lod_water_height = true; }
    };
    read_water(wd, wrld->plugin);
    if (parent_world) {
        const Record *pr = lo.winner(parent_world);
        RecordData pd;
        if (pr && pr->type == tag("WRLD") && lo.read(*pr, pd)) {
            parent_edid = pd.zstring(tag("EDID"));
            const auto *pdn = pd.find(tag("DNAM"));
            if (pdn && pdn->size >= 8 && ((use_parent & 0x01) || !wd.find(tag("DNAM")))) {
                std::memcpy(&default_land, pdn->data, 4);
                std::memcpy(&default_water, pdn->data + 4, 4);
            }
            if (use_parent & 0x02) { lod_world = parent_world; lod_edid = parent_edid; }
            if (use_parent & 0x08) { world_water = 0; lod_water = 0; have_lod_water_height = false; read_water(pd, pr->plugin); }
        }
    }
    appendf(rep, "== OSK world conversion report ==\nworld %s form 0x%08X (from %s) default land %.1f water %.1f\n",
            world_edid.c_str(), W, lo.plugins()[wrld->plugin]->name.c_str(), default_land, default_water);
    appendf(rep, "WRLD DATA flags 0x%02X, parent world 0x%08X %s, use-parent flags (PNAM) 0x%04X, LOD from %s\n", wrld_flags,
            parent_world, parent_edid.c_str(), use_parent, lod_edid.c_str());
    appendf(rep, "region x[%d..%d] y[%d..%d] (%d cells)\n", opt.min_x, opt.max_x, opt.min_y, opt.max_y,
            (opt.max_x - opt.min_x + 1) * (opt.max_y - opt.min_y + 1));

    auto in_region = [&](int x, int y) { return x >= opt.min_x && x <= opt.max_x && y >= opt.min_y && y <= opt.max_y; };

    MeshPakBounds bounds;
    if (!opt.mesh_pak.empty()) {
        std::string e;
        if (bounds.open(opt.mesh_pak, &e))
            appendf(rep, "mesh pak %s: %zu mesh spheres, %zu editor-only meshes (refs become markers)\n",
                    opt.mesh_pak.c_str(), bounds.size(), bounds.nonrender_count());
        else appendf(rep, "mesh pak %s: NOT USED (%s)\n", opt.mesh_pak.c_str(), e.c_str());
    } else {
        appendf(rep, "mesh pak: none (bounding spheres are placeholders, flag 0x%04X)\n", OSK_REFF_SPHERE_ESTIMATED);
    }

    // ---- pass 1: cells, lands, ref candidates (winners only) -------------------------------------
    std::map<std::pair<int, int>, CellInfo> cells;       // exterior cells by grid
    std::unordered_map<u32, std::pair<int, int>> cell_grid;  // cell form id -> grid
    std::unordered_map<u32, const Record *> land_by_cell;
    std::vector<const Record *> refr_recs;
    std::map<std::string, int> other_ref_types;
    u32 persistent_cell = 0;
    int persistent_cell_dups = 0;
    bool persistent_cell_has_xclc = false;
    int deleted_refs = 0, cells_total = 0;
    RecordData d;
    for (const Record &r : lo.records()) {
        if (r.parent_world != W) continue;
        if (r.type != tag("CELL") && r.type != tag("REFR") && r.type != tag("LAND") && r.type != tag("ACHR") &&
            r.type != tag("PGRE") && r.type != tag("PHZD") && r.type != tag("NAVM") && r.type != tag("PMIS") &&
            r.type != tag("PARW") && r.type != tag("PBEA") && r.type != tag("PFLA") && r.type != tag("PCON") &&
            r.type != tag("PBAR") && r.type != tag("PHZD"))
            continue;
        if (lo.winner(r.form_id) != &r) continue;
        if (r.type == tag("CELL")) {
            if (r.deleted()) continue;
            if (!lo.read(r, d, err)) return false;
            CellInfo ci;
            ci.rec = &r;
            ci.form_id = r.form_id;
            const auto *xclc = d.find(tag("XCLC"));
            if (const auto *s = d.find(tag("DATA")); s && s->size >= 1) {
                ci.data_flags = s->data[0];
                if (s->size >= 2) ci.data_flags |= (u16)(s->data[1] << 8);
            }
            // The worldspace's persistent cell is flagged persistent (0x400) and has no meaningful grid
            // (it may carry XCLC 0,0); never let it replace the real exterior cell at that grid.
            if (!xclc || xclc->size < 8 || (r.flags & esm::REC_PERSISTENT)) {
                if (persistent_cell && persistent_cell != r.form_id) persistent_cell_dups++;
                persistent_cell = r.form_id;
                persistent_cell_has_xclc = xclc != nullptr;
                continue;
            }
            s32 gx, gy;
            std::memcpy(&gx, xclc->data, 4);
            std::memcpy(&gy, xclc->data + 4, 4);
            ci.gx = gx;
            ci.gy = gy;
            cells_total++;
            cell_grid[r.form_id] = {gx, gy};
            if (!in_region(gx, gy)) continue;
            ci.edid = d.zstring(tag("EDID"));
            ci.name = lo.lstring(r, d, tag("FULL"));
            if (const auto *s = d.find(tag("XCLW")); s && s->size >= 4) {
                f32 w;
                std::memcpy(&w, s->data, 4);
                if (std::fabs(w) < 1e8f) { ci.water = w; ci.has_water_height = true; }
            }
            if (const auto *s = d.find(tag("XCWT")); s && s->size >= 4) {
                u32 v;
                std::memcpy(&v, s->data, 4);
                ci.xcwt = lo.resolve(r.plugin, v);
            }
            if (const auto *s = d.find(tag("XCLL")); s && s->size >= 20) {
                std::memcpy(ci.ambient, s->data, 4);
                std::memcpy(ci.directional, s->data + 4, 4);
                std::memcpy(ci.fog_near, s->data + 8, 4);
                std::memcpy(&ci.fog_near_d, s->data + 12, 4);
                std::memcpy(&ci.fog_far_d, s->data + 16, 4);
                if (s->size >= 76) std::memcpy(ci.fog_far, s->data + 72, 4);
            }
            if (const auto *s = d.find(tag("LTMP")); s && s->size >= 4) {
                u32 f;
                std::memcpy(&f, s->data, 4);
                ci.ltmp = lo.resolve(r.plugin, f);
            }
            cells[{gx, gy}] = ci;
        } else if (r.type == tag("LAND")) {
            if (!r.deleted() && r.parent_cell) land_by_cell[r.parent_cell] = &r;
        } else if (r.type == tag("REFR")) {
            if (r.deleted()) { deleted_refs++; continue; }
            refr_recs.push_back(&r);
        } else {
            other_ref_types[esm::tag_str(r.type)]++;
        }
    }
    for (auto &kv : cells) {
        auto it = land_by_cell.find(kv.second.form_id);
        if (it != land_by_cell.end()) kv.second.land = it->second;
    }
    // Use-parent land data (PNAM 0x01): the game draws the parent's LAND at the same grid (verified: WhiterunWorld's
    // own partial LAND copies decode to the same height ranges as Tamriel's). Terrain payloads are then keyed and
    // tagged with the parent world id, so a runtime with both paks mounted finds identical keys.
    const u32 terrain_world = (parent_world && (use_parent & 0x01)) ? parent_world : W;
    std::map<std::pair<int, int>, const Record *> parent_land;
    int own_land_ignored = 0;
    if (terrain_world != W) {
        std::unordered_map<u32, std::pair<int, int>> pcell_grid;
        RecordData pd;
        for (const Record &r : lo.records()) {
            if (r.parent_world != terrain_world || r.type != tag("CELL") || r.deleted() || lo.winner(r.form_id) != &r) continue;
            if ((r.flags & esm::REC_PERSISTENT) || !lo.read(r, pd)) continue;
            const auto *xclc = pd.find(tag("XCLC"));
            if (!xclc || xclc->size < 8) continue;
            s32 gx, gy;
            std::memcpy(&gx, xclc->data, 4);
            std::memcpy(&gy, xclc->data + 4, 4);
            if (in_region(gx, gy)) pcell_grid[r.form_id] = {gx, gy};
        }
        for (const Record &r : lo.records()) {
            if (r.type != tag("LAND") || r.parent_world != terrain_world || r.deleted() || lo.winner(r.form_id) != &r) continue;
            auto it = pcell_grid.find(r.parent_cell);
            if (it != pcell_grid.end()) parent_land[it->second] = &r;
        }
        for (const auto &kv : cells) if (kv.second.land) own_land_ignored++;
        appendf(rep, "terrain: using parent world 0x%08X LAND (%zu cells in region); own LAND records ignored: %d\n", terrain_world,
                parent_land.size(), own_land_ignored);
    }
    appendf(rep, "world cells with grid: %d, persistent world cell 0x%08X (xclc %d, extra persistent cells %d), "
                 "REFR (winning, not deleted): %zu, deleted: %d\n",
            cells_total, persistent_cell, persistent_cell_has_xclc ? 1 : 0, persistent_cell_dups, refr_recs.size(), deleted_refs);
    for (const auto &kv : other_ref_types)
        appendf(rep, "  non-REFR placed records (not converted): %s x%d\n", kv.first.c_str(), kv.second);

    cell::BaseCache bases(lo);
    cell::CellIndex cell_index(lo);
    cell::DoorStats door_stats;
    int ext_payloads = 0;

    // ---- pass 2: references --------------------------------------------------------------------
    std::vector<RefOut> refs;
    std::vector<MapMarker> map_markers;
    int grid_mismatch = 0, no_data = 0, enable_parents = 0, persistent_seen = 0;
    std::map<std::string, int> ref_plugin_hist;  // plugin providing the winning REFR (region only)
    for (const Record *rp : refr_recs) {
        const Record &r = *rp;
        bool persistent_group = r.group_kind == esm::GRP_CELL_PERSISTENT;
        auto cg = cell_grid.find(r.parent_cell);
        bool cell_has_grid = cg != cell_grid.end();
        // Temporary refs of out-of-region cells can be skipped without reading.
        if (!persistent_group && cell_has_grid && !in_region(cg->second.first, cg->second.second)) continue;
        if (!lo.read(r, d, err)) return false;
        f32 data[6];
        if (!d.get(tag("DATA"), data)) { no_data++; continue; }
        int gx, gy;
        int pgx = grid_of(data[0]), pgy = grid_of(data[1]);
        bool is_map_marker = d.find(tag("XMRK")) != nullptr;
        if (is_map_marker) {
            MapMarker mm{r.form_id, lo.lstring(r, d, tag("FULL")), {data[0], data[1], data[2]}, pgx, pgy, 0};
            if (const auto *s = d.find(tag("TNAM")); s && s->size >= 1) mm.type = s->data[0];
            map_markers.push_back(mm);
        }
        if (persistent_group || !cell_has_grid) {
            gx = pgx;
            gy = pgy;
            if (persistent_group) persistent_seen++;
        } else {
            gx = cg->second.first;
            gy = cg->second.second;
            if (gx != pgx || gy != pgy) grid_mismatch++;
        }
        if (!in_region(gx, gy)) continue;
        if (persistent_group) out.total_persistent_reassigned++;
        ref_plugin_hist[lo.plugins()[r.plugin]->name]++;
        RefOut ro;
        if (!cell::decode_ref(lo, r, d, bases, ro)) { no_data++; continue; }
        ro.gx = gx;
        ro.gy = gy;
        if (ro.enable_parent) enable_parents++;
        refs.push_back(ro);
    }
    appendf(rep, "persistent refs in world: %d, assigned to region cells by position: %d; temporary refs whose position lies outside their cell: %d; "
                 "refs without DATA: %d; refs with enable parent (XESP): %d\n",
            persistent_seen, out.total_persistent_reassigned, grid_mismatch, no_data, enable_parents);

    appendf(rep, "region refs by winning plugin:");
    for (const auto &kv : ref_plugin_hist) appendf(rep, " %s:%d", kv.first.c_str(), kv.second);
    appendf(rep, "\n");

    // ---- LTEX resolution ----------------------------------------------------------------------
    // Only the diffuse (TX00) is packed: the terrain shader samples no landscape normal map (TX01), so listing it
    // would pull an unused texture into the pak.
    std::unordered_map<u32, std::string> ltex_cache;  // diffuse
    int ltex_default_used = 0, ltex_missing_txst = 0;
    auto ltex_path = [&](u32 ltex) -> const std::string & {
        auto it = ltex_cache.find(ltex);
        if (it != ltex_cache.end()) return it->second;
        std::string p = opt.default_land_texture;
        const Record *lr = ltex ? lo.winner(ltex) : nullptr;
        if (!lr) {
            ltex_default_used++;
        } else {
            RecordData ld;
            u32 txst = 0;
            if (lo.read(*lr, ld) && ld.get(tag("TNAM"), txst)) {
                const Record *tr = lo.winner(lo.resolve(lr->plugin, txst));
                RecordData td;
                if (tr && lo.read(*tr, td)) {
                    std::string t0 = td.zstring(tag("TX00"));
                    if (!t0.empty()) p = esm::normalize_asset_path(t0, "textures/");
                }
            } else {
                ltex_missing_txst++;
            }
        }
        return ltex_cache[ltex] = p;
    };
    LtexResolver resolver = [&](u32 ltex) {
        const std::string &p = ltex_path(ltex);
        out.textures.insert(p);
        return p;
    };

    // ---- terrain + cells ---------------------------------------------------------------------
    std::map<std::pair<int, int>, std::vector<RefOut *>> refs_by_cell;
    for (auto &ro : refs) refs_by_cell[{ro.gx, ro.gy}].push_back(&ro);
    std::map<std::pair<int, int>, std::vector<f32>> heights;  // for the euler check
    std::vector<OskWorldCellEntry> index;
    cell::Accum acc;
    // [B6] water types used by the region, grass sets per terrain layer
    std::set<u32> water_used;
    if (world_water) water_used.insert(world_water);
    if (lod_water) water_used.insert(lod_water);
    for (const auto &ro : refs) if (ro.base && ro.base->water) water_used.insert(ro.base->water);
    int cells_with_water = 0, cells_xcwt = 0, cells_water_above_default = 0, grass_dropped_quads = 0;
    landscape::GrassBuilder grass;
    std::vector<double> grass_est;  // expected instances per grass cell at Skyrim spacing
    int dropped_hist[16] = {}, layer_hist[8] = {};
    f32 hmin = FLT_MAX, hmax = -FLT_MAX;
    acc.refs_csv = "form_id,base_form_id,base_type,base_edid,cell_x,cell_y,flags,model,pos_x,pos_y,pos_z,rot_x,rot_y,rot_z,scale\n";

    for (int gy = opt.min_y; gy <= opt.max_y; gy++) {
        for (int gx = opt.min_x; gx <= opt.max_x; gx++) {
            auto cit = cells.find({gx, gy});
            auto &rlist = refs_by_cell[{gx, gy}];
            if (cit == cells.end() && rlist.empty()) continue;
            CellInfo ci;
            if (cit != cells.end()) ci = cit->second;
            if (terrain_world != W) {
                auto pl = parent_land.find({gx, gy});
                ci.land = pl == parent_land.end() ? nullptr : pl->second;
            }
            CellStats cs;
            cs.gx = gx;
            cs.gy = gy;
            cs.form_id = ci.form_id;
            cs.editor_id = ci.edid;
            cs.name = ci.name;
            OskCellHeader ch{};
            ch.magic = OSK_CELL_MAGIC;
            ch.version = OSK_WORLD_VERSION;
            ch.flags = OSK_CELLF_EXTERIOR;
            ch.form_id = ci.form_id;
            ch.world_form_id = W;
            ch.grid_x = (s16)gx;
            ch.grid_y = (s16)gy;
            ch.water_height = ci.has_water_height ? ci.water : default_water;
            if (ci.data_flags & 0x2) ch.flags |= OSK_CELLF_HAS_WATER;
            std::memcpy(ch.ambient, ci.ambient, 4);
            std::memcpy(ch.directional, ci.directional, 4);
            std::memcpy(ch.fog_near_color, ci.fog_near, 4);
            std::memcpy(ch.fog_far_color, ci.fog_far, 4);
            ch.fog_near = ci.fog_near_d;
            ch.fog_far = ci.fog_far_d;
            ch.lighting_template = ci.ltmp;
            ch.water_form_id = ci.xcwt ? ci.xcwt : world_water;
            if (ci.xcwt) cells_xcwt++;
            if (ch.flags & OSK_CELLF_HAS_WATER) {
                cells_with_water++;
                if (ch.water_form_id) water_used.insert(ch.water_form_id);
                if (ch.water_height > default_water) cells_water_above_default++;
            }
            std::snprintf(ch.editor_id, sizeof ch.editor_id, "%s", ci.edid.c_str());
            cs.water = ch.water_height;
            f32 bmin[3] = {gx * OSK_CELL_SIZE, gy * OSK_CELL_SIZE, FLT_MAX};
            f32 bmax[3] = {(gx + 1) * OSK_CELL_SIZE, (gy + 1) * OSK_CELL_SIZE, -FLT_MAX};

            // terrain
            if (ci.land) {
                RecordData ld;
                LandData land;
                if (lo.read(*ci.land, ld, err) && parse_land(lo, *ci.land, ld, land, err)) {
                    std::vector<u8> tp;
                    TerrainBuildStats ts;
                    build_terrain_payload(land, terrain_world, gx, gy, default_land, resolver, tp, ts);
                    Payload p;
                    p.key = osk_synth_key(OSK_ASSET_TERRAIN, terrain_world, (u32)(s32)gx, (u32)(s32)gy);
                    p.type = OSK_ASSET_TERRAIN;
                    p.bytes = std::move(tp);
                    char nm[96];
                    std::snprintf(nm, sizeof nm, "terrain:%s:%d,%d", world_edid.c_str(), gx, gy);
                    p.name = nm;
                    ch.terrain_key = p.key;
                    ch.flags |= OSK_CELLF_HAS_TERRAIN;
                    out.payloads.push_back(std::move(p));
                    cs.terrain = true;
                    cs.tz_min = ts.z_min;
                    cs.tz_max = ts.z_max;
                    bmin[2] = std::min(bmin[2], ts.z_min);
                    bmax[2] = std::max(bmax[2], ts.z_max);
                    hmin = std::min(hmin, ts.z_min);
                    hmax = std::max(hmax, ts.z_max);
                    for (int q = 0; q < 4; q++) {
                        cs.layers[q] = ts.layer_count[q];
                        cs.dropped[q] = ts.dropped_layers[q];
                        dropped_hist[std::min(15, ts.dropped_layers[q])]++;
                        layer_hist[std::min(7, ts.layer_count[q])]++;
                    }
                    if (opt.grass) {
                        OskGrassCell gc{};
                        gc.grid_x = (s16)gx;
                        gc.grid_y = (s16)gy;
                        gc.seed = landscape::grass_cell_seed(terrain_world, gx, gy);
                        bool any = false;
                        for (int q = 0; q < 4; q++) {
                            for (int k = 0; k < OSK_TERRAIN_QUAD_LAYERS; k++) {
                                gc.set[q][k] = OSK_GRASS_NONE;
                                if (k >= ts.layer_count[q]) continue;
                                gc.set[q][k] = grass.set_for_ltex(lo, ts.slot_ltex[q][k]);
                                if (gc.set[q][k] != OSK_GRASS_NONE) any = true;
                            }
                            for (u32 dl : ts.dropped_ltex[q])
                                if (grass.set_for_ltex(lo, dl) != OSK_GRASS_NONE) { grass_dropped_quads++; break; }
                        }
                        if (any) {
                            grass.cells.push_back(gc);
                            // cost estimate: expected instances in this cell at Skyrim's candidate spacing
                            // (OSK_GRASS_SKYRIM_SPACING) = sum over quadrants/slots of mean layer weight x sum(density)/100
                            const u8 *tb = out.payloads.back().bytes.data();
                            const OskTerrainHeader *th = (const OskTerrainHeader *)tb;
                            double exp = 0;
                            const double cand = (2048.0 / OSK_GRASS_SKYRIM_SPACING) * (2048.0 / OSK_GRASS_SKYRIM_SPACING);
                            for (int q = 0; q < 4; q++) {
                                double wsum[5] = {};
                                const u8 *wq = tb + th->quad[q].weight_offset;
                                for (int v = 0; v < kQuadVerts; v++) {
                                    double rest = 1.0;
                                    for (int k = 0; k < 4; k++) { double w = wq[v * 4 + k] / 255.0; wsum[k + 1] += w; rest -= w; }
                                    wsum[0] += std::max(0.0, rest);
                                }
                                for (int k = 0; k < OSK_TERRAIN_QUAD_LAYERS; k++) {
                                    if (gc.set[q][k] == OSK_GRASS_NONE) continue;
                                    const OskGrassSet &gs = grass.sets[gc.set[q][k]];
                                    double dens = 0;
                                    for (u16 j = 0; j < gs.count; j++) dens += grass.types[grass.list[gs.first + j]].density / 100.0;
                                    exp += wsum[k] / kQuadVerts * dens * cand;
                                }
                            }
                            grass_est.push_back(exp);
                        }
                    }
                    std::vector<f32> hv(land.heights, land.heights + kLandGrid * kLandGrid);
                    if (!land.has_heights) std::fill(hv.begin(), hv.end(), default_land);
                    heights[{gx, gy}] = std::move(hv);
                }
            }

            // refs + side table (doors, full light data, rooms/portals)
            std::vector<u8> cb;
            cell::serialize_cell(ch, rlist, bounds, opt.placeholder_radius, bmin, bmax, cs, acc, cb);
            const u64 ckey = cell::exterior_cell_key(W, gx, gy);
            {
                OskCellLighting lt{};
                const Record *crec = cit != cells.end() ? ci.rec : nullptr;
                RecordData cdd;
                bool have_cd = crec && lo.read(*crec, cdd);
                if (have_cd) cell::resolve_lighting(lo, *crec, cdd, lt);
                else lt.source = OSK_LIGHTING_SRC_NONE;
                std::vector<u8> xb;
                if (cell::build_cell_ext(lo, cell_index, ckey, ch, have_cd ? crec : nullptr, have_cd ? &cdd : nullptr, lt,
                                         rlist, false, xb, door_stats)) {
                    ch.flags |= OSK_CELLF_HAS_EXT;
                    std::memcpy(cb.data() + offsetof(OskCellHeader, flags), &ch.flags, 2);
                    std::memcpy(xb.data() + offsetof(OskCellExtHeader, flags), &ch.flags, 2);
                    Payload xp;
                    xp.key = cell::cell_ext_key(ckey);
                    xp.type = OSK_ASSET_RECORDS;
                    xp.bytes = std::move(xb);
                    char xn[96];
                    std::snprintf(xn, sizeof xn, "cellx:%s:%d,%d", world_edid.c_str(), gx, gy);
                    xp.name = xn;
                    out.payloads.push_back(std::move(xp));
                    ext_payloads++;
                }
            }
            Payload p;
            p.bytes = std::move(cb);
            p.key = ckey;
            p.type = OSK_ASSET_CELL;
            char nm[96];
            std::snprintf(nm, sizeof nm, "cell:%s:%d,%d", world_edid.c_str(), gx, gy);
            p.name = nm;
            out.payloads.push_back(std::move(p));

            OskWorldCellEntry ce{};
            ce.grid_x = (s16)gx;
            ce.grid_y = (s16)gy;
            ce.flags = ch.flags;
            ce.ref_count = (u16)std::min(cs.rendered, 65535);
            ce.z_min = bmin[2];
            ce.z_max = bmax[2];
            index.push_back(ce);
            out.total_refs += cs.refs;
            out.total_rendered += cs.rendered;
            out.cells.push_back(cs);
        }
    }

    out.meshes.insert(acc.meshes.begin(), acc.meshes.end());
    out.refs_csv = std::move(acc.refs_csv);

    // ---- LOD index ------------------------------------------------------------------------------
    std::vector<OskWorldLodEntry> lods;
    int lod_total[2][4] = {};
    int lod_no_texture = 0;
    int tree_lod_blocks = 0, tree_blocks_out = 0, tree_lod_failed = 0;
    size_t tree_bytes = 0;
    landscape::TreeLodStats tree_stats;
    {
        const std::string wl = lower(lod_edid);
        const std::string pre_t = "meshes/terrain/" + wl + "/" + wl + ".";
        const std::string pre_o = "meshes/terrain/" + wl + "/objects/" + wl + ".";
        const std::string pre_tree = "meshes/terrain/" + wl + "/trees/";
        std::set<std::string> seen;
        std::set<std::string> have_archive(opt.archive_files.begin(), opt.archive_files.end());
        for (const auto &f : opt.archive_files) {
            int kind;
            const char *rest;
            if (f.compare(0, pre_o.size(), pre_o) == 0) { kind = 1; rest = f.c_str() + pre_o.size(); }
            else if (f.compare(0, pre_t.size(), pre_t) == 0) { kind = 0; rest = f.c_str() + pre_t.size(); }
            else continue;
            int L, x, y;
            char ext[8] = {};
            if (std::sscanf(rest, "%d.%d.%d.%3s", &L, &x, &y, ext) != 4) continue;
            if ((kind == 0 && std::strcmp(ext, "btr") != 0) || (kind == 1 && std::strcmp(ext, "bto") != 0)) continue;
            int li = L == 4 ? 0 : L == 8 ? 1 : L == 16 ? 2 : L == 32 ? 3 : -1;
            if (li < 0 || !seen.insert(f).second) continue;
            lod_total[kind][li]++;
            int m = opt.lod_margin[li];
            if (x + L - 1 < opt.min_x - m || x > opt.max_x + m || y + L - 1 < opt.min_y - m || y > opt.max_y + m) continue;
            if (kind == 0) { // T-WORLD: vanilla ships some .btr blocks without their diffuse (MarkarthWorld: all 277); they
                             // would draw with the white fallback texture, so they are left out of the index
                char t[160];
                std::snprintf(t, sizeof t, "textures/terrain/%s/%s.%d.%d.%d.dds", wl.c_str(), wl.c_str(), L, x, y);
                if (!have_archive.count(t)) { lod_no_texture++; continue; }
            }
            OskWorldLodEntry e{};
            e.grid_x = (s16)x;
            e.grid_y = (s16)y;
            e.level = (u8)L;
            e.kind = (u8)kind;
            e.mesh_key = osk_path_key(f.c_str());
            lods.push_back(e);
            out.meshes.insert(f);
            // LOD textures referenced by the block meshes (B1 also discovers them from the NIFs; listing them here
            // keeps textures_needed.txt complete): terrain blocks have per-block diffuse + normal, object blocks share
            // one atlas per world.
            if (kind == 0) {
                char t[160];
                std::snprintf(t, sizeof t, "textures/terrain/%s/%s.%d.%d.%d", wl.c_str(), wl.c_str(), L, x, y);
                for (const char *suf : {".dds", "_n.dds"}) {
                    std::string tp = std::string(t) + suf;
                    if (have_archive.count(tp)) out.textures.insert(tp);
                }
            } else {
                for (const char *suf : {".objects.dds", ".objects_n.dds"}) {
                    std::string tp = "textures/terrain/" + wl + "/objects/" + wl + suf;
                    if (have_archive.count(tp)) out.textures.insert(tp);
                }
            }
        }
        // [B6] tree LOD (.btt) -> OSKB blocks, OskWorldLodEntry kind 2
        std::vector<landscape::LstEntry> lst;
        const std::string lst_path = pre_tree + wl + ".lst";
        const std::string atlas_path = "textures/terrain/" + wl + "/trees/" + wl + "treelod.dds";
        bool have_lst = false;
        if (opt.tree_lod && opt.read_archive && have_archive.count(lst_path)) {
            std::vector<u8> b;
            std::string e;
            if (opt.read_archive(lst_path, b) && landscape::parse_lst(b.data(), b.size(), lst, &e)) have_lst = true;
            else appendf(rep, "tree LOD: %s unreadable (%s)\n", lst_path.c_str(), e.c_str());
        }
        const u64 atlas_key = osk_path_key(atlas_path.c_str());
        for (const auto &f : opt.archive_files) {
            if (f.compare(0, pre_tree.size(), pre_tree) != 0) continue;
            int L, x, y;
            char ext[8] = {};
            if (std::sscanf(f.c_str() + pre_tree.size() + wl.size() + 1, "%d.%d.%d.%3s", &L, &x, &y, ext) != 4 ||
                f.compare(pre_tree.size(), wl.size() + 1, wl + ".") != 0 || std::strcmp(ext, "btt") != 0)
                continue;
            tree_lod_blocks++;
            if (!have_lst) continue;
            int m = opt.tree_lod_margin;
            if (x + L - 1 < opt.min_x - m || x > opt.max_x + m || y + L - 1 < opt.min_y - m || y > opt.max_y + m) continue;
            std::vector<u8> b;
            std::vector<landscape::BttInstance> inst;
            std::string e;
            if (!opt.read_archive(f, b) || !landscape::parse_btt(b.data(), b.size(), inst, &e)) {
                tree_lod_failed++;
                appendf(rep, "tree LOD: %s failed (%s)\n", f.c_str(), e.c_str());
                continue;
            }
            Payload p;
            landscape::build_treelod_payload(lst, inst, lod_world, (u32)L, x, y, atlas_key, p.bytes, tree_stats);
            p.key = osk_treelod_key(lod_world, (u32)L, x, y);
            p.type = OSK_ASSET_WORLD;
            p.name = "treelod:" + f;
            OskWorldLodEntry le{};
            le.grid_x = (s16)x;
            le.grid_y = (s16)y;
            le.level = (u8)L;
            le.kind = 2;
            le.mesh_key = p.key;
            lods.push_back(le);
            out.payloads.push_back(std::move(p));
            tree_blocks_out++;
            tree_bytes += out.payloads.back().bytes.size();
        }
        if (tree_blocks_out && have_archive.count(atlas_path)) out.textures.insert(atlas_path);
        std::sort(lods.begin(), lods.end(), [](const OskWorldLodEntry &a, const OskWorldLodEntry &b) {
            if (a.kind != b.kind) return a.kind < b.kind;
            if (a.level != b.level) return a.level < b.level;
            if (a.grid_y != b.grid_y) return a.grid_y < b.grid_y;
            return a.grid_x < b.grid_x;
        });
        out.lod_entries = (int)lods.size();
    }

    // ---- [B6] water table + grass table -------------------------------------------------------------
    std::string water_rep;
    if (opt.water) {
        std::vector<OskWaterType> wt;
        for (u32 f : water_used) {
            const Record *r = lo.winner(f);
            RecordData x;
            if (!r || r->type != tag("WATR") || !lo.read(*r, x)) { appendf(water_rep, "  WATR 0x%08X: not found\n", f); continue; }
            OskWaterType t;
            std::vector<std::string> noise;
            landscape::decode_watr(lo, *r, x, t, noise);
            for (const auto &n : noise) if (!n.empty()) out.textures.insert(n);
            appendf(water_rep, "  WATR 0x%08X %-24s opacity %u flags 0x%02X shallow %u,%u,%u deep %u,%u,%u refl %u,%u,%u fog above %.0f..%.0f x%.2f "
                               "under %.0f..%.0f x%.2f reflectivity %.2f fresnel %.3f sunspec %.0f/%.2f noise uv %.0f,%.0f,%.0f amp %.2f,%.2f,%.2f\n",
                    t.form_id, t.editor_id, t.opacity, t.flags, t.shallow_color[0], t.shallow_color[1], t.shallow_color[2], t.deep_color[0],
                    t.deep_color[1], t.deep_color[2], t.reflection_color[0], t.reflection_color[1], t.reflection_color[2], t.fog_above_near,
                    t.fog_above_far, t.fog_above_amount, t.fog_under_near, t.fog_under_far, t.fog_under_amount, t.reflectivity, t.fresnel,
                    t.sun_specular_power, t.sun_specular_magnitude, t.noise_uv_scale[0], t.noise_uv_scale[1], t.noise_uv_scale[2],
                    t.noise_amplitude[0], t.noise_amplitude[1], t.noise_amplitude[2]);
            appendf(water_rep, "      noise textures %s | %s | %s; refraction %.1f reflection %.2f spec %.0f/r%.0f/b%.2f depth %.2f,%.2f,%.2f,%.2f "
                               "wind dir %.0f,%.0f,%.0f speed %.2f,%.2f,%.2f velocity %.1f,%.1f,%.1f\n",
                    noise[0].c_str(), noise[1].c_str(), noise[2].c_str(), t.refraction_magnitude, t.reflection_magnitude, t.specular_power,
                    t.specular_radius, t.specular_brightness, t.depth[0], t.depth[1], t.depth[2], t.depth[3], t.noise_wind_dir[0],
                    t.noise_wind_dir[1], t.noise_wind_dir[2], t.noise_wind_speed[0], t.noise_wind_speed[1], t.noise_wind_speed[2],
                    t.linear_velocity[0], t.linear_velocity[1], t.linear_velocity[2]);
            wt.push_back(t);
        }
        landscape::WaterWorld ww;
        ww.world_form_id = W;
        ww.wrld_flags = wrld_flags;
        ww.default_water = world_water;
        ww.lod_water = lod_water;
        ww.default_water_height = default_water;
        ww.lod_water_height = have_lod_water_height ? lod_water_height : default_water;
        Payload p;
        landscape::build_water_payload(ww, wt, p.bytes);
        p.key = osk_water_table_key(W);
        p.type = OSK_ASSET_WORLD;
        p.name = "water:" + world_edid;
        out.payloads.push_back(std::move(p));
        out.water_types = (int)wt.size();
    }
    if (opt.grass) {
        Payload p;
        grass.build(W, terrain_world, opt.grass_spacing, opt.grass_radius, p.bytes);
        p.key = osk_grass_table_key(W);
        p.type = OSK_ASSET_WORLD;
        p.name = "grass:" + world_edid;
        out.payloads.push_back(std::move(p));
        for (const auto &m : grass.models) if (!m.empty()) out.meshes.insert(m);
        out.grass_types = (int)grass.types.size();
        out.grass_cells = (int)grass.cells.size();
    }
    out.tree_lod_blocks = tree_blocks_out;
    out.tree_lod_instances = tree_stats.instances;
    out.enable_parents = acc.enable_parent_total;

    // ---- world index payload ----------------------------------------------------------------------
    {
        std::sort(index.begin(), index.end(), [](const OskWorldCellEntry &a, const OskWorldCellEntry &b) {
            return a.grid_y != b.grid_y ? a.grid_y < b.grid_y : a.grid_x < b.grid_x;
        });
        OskWorldHeader wh{};
        wh.magic = OSK_WORLD_MAGIC;
        wh.version = OSK_WORLD_VERSION;
        wh.world_form_id = W;
        std::snprintf(wh.editor_id, sizeof wh.editor_id, "%s", world_edid.c_str());
        wh.min_x = (s16)opt.min_x; wh.min_y = (s16)opt.min_y; wh.max_x = (s16)opt.max_x; wh.max_y = (s16)opt.max_y;
        wh.default_water_height = default_water;
        wh.default_land_height = default_land;
        // B3 (documented in world_FORMAT_NOTES.md): flags = WRLD DATA flags; reserved[0] = parent world (WNAM),
        // reserved[1] = PNAM use-parent flags, reserved[2] = world whose LOD blocks the LOD entries reference.
        wh.flags = wrld_flags;
        wh.reserved[0] = parent_world;
        wh.reserved[1] = use_parent;
        wh.reserved[2] = lod_world;
        size_t off = align_up(sizeof wh, 16);
        wh.cell_count = (u32)index.size();
        wh.cell_offset = (u32)off;
        off = align_up(off + index.size() * sizeof(OskWorldCellEntry), 16);
        wh.lod_count = (u32)lods.size();
        wh.lod_offset = (u32)off;
        off += lods.size() * sizeof(OskWorldLodEntry);
        Payload p;
        p.bytes.assign(align_up(off, 16), 0);
        std::memcpy(p.bytes.data(), &wh, sizeof wh);
        if (!index.empty()) std::memcpy(p.bytes.data() + wh.cell_offset, index.data(), index.size() * sizeof(OskWorldCellEntry));
        if (!lods.empty()) std::memcpy(p.bytes.data() + wh.lod_offset, lods.data(), lods.size() * sizeof(OskWorldLodEntry));
        p.key = osk_synth_key(OSK_ASSET_WORLD, W, 0, 0);
        p.type = OSK_ASSET_WORLD;
        p.name = "world:" + world_edid;
        out.payloads.push_back(std::move(p));
    }

    // ---- Euler convention check (roads should follow the terrain normal) ------------------------
    std::string euler;
    if (opt.euler_check) {
        auto terrain_normal = [&](f32 x, f32 y, f32 n[3]) -> bool {
            int gx = grid_of(x), gy = grid_of(y);
            auto it = heights.find({gx, gy});
            if (it == heights.end()) return false;
            const auto &h = it->second;
            int cx = (int)std::lround((x - (f32)gx * OSK_CELL_SIZE) / 128.f), cy = (int)std::lround((y - (f32)gy * OSK_CELL_SIZE) / 128.f);
            cx = std::max(1, std::min(31, cx));
            cy = std::max(1, std::min(31, cy));
            f32 dx = (h[cy * 33 + cx + 1] - h[cy * 33 + cx - 1]) / 256.f;
            f32 dy = (h[(cy + 1) * 33 + cx] - h[(cy - 1) * 33 + cx]) / 256.f;
            f32 l = std::sqrt(dx * dx + dy * dy + 1.f);
            n[0] = -dx / l; n[1] = -dy / l; n[2] = 1.f / l;
            return true;
        };
        int count = 0, a_better = 0, b_better = 0, a_within = 0, b_within = 0;
        double a_sum = 0, b_sum = 0;
        for (const auto &ro : refs) {
            if (!ro.base || ro.base->model.find("/roads/") == std::string::npos) continue;
            if (std::fabs(ro.r.rot[0]) < 0.02f && std::fabs(ro.r.rot[1]) < 0.02f) continue;
            f32 n[3];
            if (!terrain_normal(ro.r.pos[0], ro.r.pos[1], n)) continue;
            f32 s = ro.r.scale != 0 ? ro.r.scale : 1.f;
            f32 ua[3] = {ro.r.world[2] / s, ro.r.world[6] / s, ro.r.world[10] / s};
            f32 mb[9];
            skyrim_ref_matrix_zyx_alt(ro.r.rot, mb);
            f32 ub[3] = {mb[2], mb[5], mb[8]};
            auto ang = [&](const f32 u[3]) {
                double c = u[0] * n[0] + u[1] * n[1] + u[2] * n[2];
                return std::acos(std::max(-1.0, std::min(1.0, c))) * 180.0 / M_PI;
            };
            double ea = ang(ua), eb = ang(ub);
            count++;
            a_sum += ea;
            b_sum += eb;
            if (ea < eb) a_better++; else if (eb < ea) b_better++;
            if (ea < 5) a_within++;
            if (eb < 5) b_within++;
        }
        appendf(euler, "euler check (tilted road refs vs terrain normal): n=%d\n", count);
        if (count) {
            appendf(euler, "  XYZ (R=Rx(-x)Ry(-y)Rz(-z), USED): mean err %.2f deg, <5deg %.1f%%, better in %d\n", a_sum / count,
                    100.0 * a_within / count, a_better);
            appendf(euler, "  ZYX (R=Rz(-z)Ry(-y)Rx(-x), alt) : mean err %.2f deg, <5deg %.1f%%, better in %d\n", b_sum / count,
                    100.0 * b_within / count, b_better);
        }
    }

    // ---- report -----------------------------------------------------------------------------------
    appendf(rep, "\ncells converted: %zu, refs: %d (rendered %d, markers %d, base without model %d, unknown base type %d, "
                 "lights %d), spheres estimated: %d\n",
            out.cells.size(), out.total_refs, out.total_rendered, acc.marker_total, acc.no_model_total, acc.unknown_total, acc.light_total,
            acc.estimated_total);
    appendf(rep, "cell side tables (OSKX): %d; door links %d (to interior %d, to exterior %d [dest in persistent cell %d], unresolved %d)\n",
            ext_payloads, door_stats.links, door_stats.to_interior, door_stats.to_exterior, door_stats.persistent_dest,
            door_stats.unresolved);
    appendf(rep, "unique meshes (refs): %zu incl. LOD; textures (terrain layers + LOD): %zu; LOD entries in index: %zu\n", out.meshes.size(),
            out.textures.size(), lods.size());
    appendf(rep, "LOD meshes available in archives: btr L4/8/16/32 = %d/%d/%d/%d, bto = %d/%d/%d/%d\n", lod_total[0][0],
            lod_total[0][1], lod_total[0][2], lod_total[0][3], lod_total[1][0], lod_total[1][1], lod_total[1][2],
            lod_total[1][3]);
    if (lod_no_texture) appendf(rep, "terrain LOD blocks dropped: diffuse texture not in the archives: %d\n", lod_no_texture);
    appendf(rep, "tree LOD (.btt -> OSKB, LOD kind 2): %d blocks in archives, %d converted (margin %d cells, %d failed), %d instances, "
                 "%d cells, %d unknown-type instances dropped, %zu bytes; atlas %s\n",
            tree_lod_blocks, tree_blocks_out, opt.tree_lod_margin, tree_lod_failed, tree_stats.instances, tree_stats.cells,
            tree_stats.unknown_type, tree_bytes, out.textures.count("textures/terrain/" + lower(lod_edid) + "/trees/" + lower(lod_edid) + "treelod.dds") ? "listed" : "NOT listed");
    appendf(rep, "enable parents (XESP, stored v1.4): %d refs (opposite %d, parent in same cell %d)\n", acc.enable_parent_total,
            acc.enable_parent_opposite, acc.enable_parent_same_cell);
    appendf(rep, "water: world NAM2 0x%08X, LOD water NAM3 0x%08X height %s%.1f; cells with water %d (XCWT override %d, water height above %.0f: %d); %d WATR types\n",
            world_water, lod_water, have_lod_water_height ? "" : "(default) ", have_lod_water_height ? lod_water_height : default_water,
            cells_with_water, cells_xcwt, default_water, cells_water_above_default, out.water_types);
    rep += water_rep;
    appendf(rep, "grass: %zu GRAS types, %zu LTEX grass sets, %zu cells with grass; quadrants whose dropped terrain layers carried grass: %d; "
                 "GRAS not found %d\n", grass.types.size(), grass.sets.size(), grass.cells.size(), grass_dropped_quads, grass.gras_missing);
    if (!grass_est.empty()) {
        std::vector<double> e = grass_est;
        std::sort(e.begin(), e.end());
        double sum = 0;
        for (double v : e) sum += v;
        const double mean = sum / e.size();
        const double vita_area = M_PI * opt.grass_radius * opt.grass_radius / (OSK_CELL_SIZE * OSK_CELL_SIZE);  // in cells
        const double k = (OSK_GRASS_SKYRIM_SPACING / opt.grass_spacing) * (OSK_GRASS_SKYRIM_SPACING / opt.grass_spacing);
        appendf(rep, "grass cost (estimate from GRAS density x terrain layer weights): expected instances per grass cell at Skyrim spacing %.0f: "
                     "mean %.0f, median %.0f, max %.0f; Vita budget (spacing %.0f, radius %.0f = %.2f cells, density kept = probability x %.3f): "
                     "mean %.0f, max %.0f instances in view range\n",
                OSK_GRASS_SKYRIM_SPACING, mean, e[e.size() / 2], e.back(), opt.grass_spacing, opt.grass_radius, vita_area, k,
                mean * vita_area * k, e.back() * vita_area * k);
    }
    for (size_t i = 0; i < grass.types.size(); i++) {
        const OskGrassType &g = grass.types[i];
        appendf(rep, "  GRAS 0x%08X %-28s density %3u slope %2u..%2u water %u/%u pos %.0f height %.2f color %.2f wave %.1f flags 0x%X %s\n", g.form_id,
                g.editor_id, g.density, g.min_slope, g.max_slope, g.units_from_water, g.water_mode, g.position_range, g.height_range,
                g.color_range, g.wave_period, g.flags, grass.models[i].c_str());
    }
    if (!opt.archive_files.empty()) {
        std::set<std::string> have(opt.archive_files.begin(), opt.archive_files.end());
        std::vector<std::string> miss_m, miss_t;
        for (const auto &m : out.meshes) if (!have.count(m)) miss_m.push_back(m);
        for (const auto &t : out.textures) if (!have.count(t)) miss_t.push_back(t);
        appendf(rep, "needed paths missing from archives: meshes %zu, textures %zu\n", miss_m.size(), miss_t.size());
        for (size_t i = 0; i < miss_m.size() && i < 25; i++) appendf(rep, "  missing mesh: %s\n", miss_m[i].c_str());
        for (size_t i = 0; i < miss_t.size() && i < 25; i++) appendf(rep, "  missing texture: %s\n", miss_t[i].c_str());
    }
    if (hmin <= hmax) appendf(rep, "terrain height range: %.1f .. %.1f\n", hmin, hmax);
    appendf(rep, "LTEX lookups falling back to default texture (%s): %d; LTEX without TXST: %d\n", opt.default_land_texture.c_str(),
            ltex_default_used, ltex_missing_txst);
    appendf(rep, "quadrant layer counts (incl. base):");
    for (int i = 0; i < 8; i++) if (layer_hist[i]) appendf(rep, " %d:%d", i, layer_hist[i]);
    appendf(rep, "\ndropped layers histogram (per quadrant):");
    for (int i = 0; i < 16; i++) if (dropped_hist[i]) appendf(rep, " %d:%d", i, dropped_hist[i]);
    appendf(rep, "\nbase types of refs:");
    for (const auto &kv : acc.base_type_hist) appendf(rep, " %s:%d", kv.first.c_str(), kv.second);
    appendf(rep, "\nunknown base types:");
    for (const auto &kv : acc.unknown_hist) appendf(rep, " %s:%d", kv.first.c_str(), kv.second);
    appendf(rep, "\nbase types without model (skipped):");
    for (const auto &kv : acc.nomodel_hist) appendf(rep, " %s:%d", kv.first.c_str(), kv.second);
    appendf(rep, "\n\n%s", euler.c_str());
    appendf(rep, "\nmap markers in world (name, grid, pos):\n");
    std::sort(map_markers.begin(), map_markers.end(), [](const MapMarker &a, const MapMarker &b) { return a.name < b.name; });
    for (const auto &m : map_markers)
        appendf(rep, "  %-32s grid (%4d,%4d) pos (%9.1f,%9.1f,%8.1f) form 0x%08X type %u%s\n", m.name.c_str(), m.gx, m.gy,
                m.pos[0], m.pos[1], m.pos[2], m.form_id, m.type, in_region(m.gx, m.gy) ? "  [in region]" : "");
    appendf(rep, "\nper-cell: grid form edid name refs rendered markers nomodel unknown lights disabled persistent meshes "
                 "terrain tz_min tz_max z_min z_max water layers(q0..3) dropped(q0..3)\n");
    for (const auto &c : out.cells)
        appendf(rep, "  (%3d,%3d) 0x%08X %-20s %-16s %4d %4d %3d %3d %3d %3d %3d %3d %3d %d %8.1f %8.1f %8.1f %8.1f %7.1f %d%d%d%d %d%d%d%d\n",
                c.gx, c.gy, c.form_id, c.editor_id.c_str(), c.name.c_str(), c.refs, c.rendered, c.markers, c.no_model,
                c.unknown_base, c.lights, c.disabled, c.persistent, c.meshes, c.terrain ? 1 : 0, c.tz_min, c.tz_max, c.z_min,
                c.z_max, c.water, c.layers[0], c.layers[1], c.layers[2], c.layers[3], c.dropped[0], c.dropped[1],
                c.dropped[2], c.dropped[3]);
    return true;
}

}  // namespace world
}  // namespace osk
