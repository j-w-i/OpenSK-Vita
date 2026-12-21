// Shared cell building blocks. See cell_build.h.
#include "mesh_variants.h"
#include "cell_build.h"
#include "landscape_convert.h"

#include "world_math.h"

#include <osk/hash.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace osk {
namespace cell {

using esm::Record;
using esm::RecordData;
using esm::tag;

void appendf(std::string &s, const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n > 0) s.append(buf, std::min<size_t>((size_t)n, sizeof buf - 1));
}

namespace {
size_t align_up(size_t v, size_t a) { return (v + a - 1) & ~(a - 1); }
inline u32 rd32(const u8 *p) { u32 v; std::memcpy(&v, p, 4); return v; }
inline f32 rdf(const u8 *p) { f32 v; std::memcpy(&v, p, 4); return v; }
}  // namespace

bool type_has_world_model(u32 t) {
    static const u32 types[] = {tag("STAT"), tag("MSTT"), tag("TREE"), tag("FLOR"), tag("FURN"), tag("DOOR"),
                                tag("CONT"), tag("ACTI"), tag("TACT"), tag("LIGH"), tag("ADDN"), tag("MISC"),
                                tag("WEAP"), tag("ARMO"), tag("BOOK"), tag("ALCH"), tag("INGR"), tag("KEYM"),
                                tag("SLGM"), tag("AMMO"), tag("SCRL"), tag("IDLM"), tag("APPA"), tag("NOTE")};
    for (u32 x : types) if (x == t) return true;
    return false;
}

bool model_looks_like_marker(const std::string &m) {
    // meshes/marker_*.nif, meshes/markers/..., meshes/editor/... (all editor-only geometry)
    size_t s = m.find_last_of('/');
    std::string file = s == std::string::npos ? m : m.substr(s + 1);
    // A model elsewhere with "marker" in its name is judged by its shapes, not its name: osk-mesh lists the ones whose
    // every shape is editor-only (furniture/wallleanmarker.nif, critters/crittermarkersmall.nif, autoloadmarker01.nif)
    // in meshes_nonrender.txt, and their refs become markers there (build_cell_payload). Furniture whose model is named
    // a marker is often the visible thing: furniture/blacksmithforgemarker.nif is the whole forge, and the smelter,
    // tanning rack and wall shackles are drawn from their *marker.nif too (STAGE_FORMAT world 3).
    return file.compare(0, 6, "marker") == 0 || file.compare(0, 7, "xmarker") == 0 ||
           m.find("/markers/") != std::string::npos || m.compare(0, 14, "meshes/marker/") == 0 ||
           m.compare(0, 15, "meshes/markers/") == 0 || m.compare(0, 14, "meshes/editor/") == 0;
}

static oskv::Variants g_variants;
bool load_mesh_variants(const std::string &file) { return g_variants.load(file); }

const BaseInfo *BaseCache::get(u32 fid) {
    auto it = bases_.find(fid);
    if (it != bases_.end()) return &it->second;
    BaseInfo bi;
    const Record *br = lo_.winner(fid);
    if (br && !br->deleted()) {
        bi.type = br->type;
        RecordData bd;
        if (lo_.read(*br, bd)) {
            bi.edid = bd.zstring(tag("EDID"));
            std::string m = bd.zstring(br->type == tag("ARMO") ? tag("MOD2") : tag("MODL"));
            if (!m.empty()) bi.model = esm::normalize_asset_path(m, "meshes/");
            if (auto vi = g_variants.by_base.find(fid); vi != g_variants.by_base.end()) bi.model = vi->second;
            bi.water = landscape::activator_water(lo_, *br, bd);
            if (br->type == tag("LIGH")) {
                bi.is_light = true;
                if (const auto *s = bd.find(tag("DATA")); s && s->size >= 16) {
                    std::memcpy(&bi.light_time, s->data, 4);
                    std::memcpy(&bi.light_radius, s->data + 4, 4);
                    std::memcpy(bi.light_color, s->data + 8, 4);
                    std::memcpy(&bi.light_flags, s->data + 12, 4);
                    if (s->size >= 40) {
                        bi.light_falloff = rdf(s->data + 16);
                        bi.light_fov = rdf(s->data + 20);
                        bi.light_near_clip = rdf(s->data + 24);
                        bi.light_flicker_period_inv = rdf(s->data + 28);
                        bi.light_intensity_amp = rdf(s->data + 32);
                        bi.light_movement_amp = rdf(s->data + 36);
                    }
                }
                if (const auto *s = bd.find(tag("FNAM")); s && s->size >= 4) std::memcpy(&bi.light_fade, s->data, 4);
            }
        }
        u32 t = br->type;
        // Editor-only placements: idle markers, sound markers, acoustic spaces, marker STATs.
        if (t == tag("IDLM") || t == tag("SOUN") || t == tag("ASPC") || (t == tag("STAT") && (br->flags & esm::REC_STAT_MARKER)) ||
            (!bi.model.empty() && model_looks_like_marker(bi.model))) {
            bi.kind = BK_MARKER;
            bi.ref_flags |= OSK_REFF_MARKER;
        } else if (type_has_world_model(t)) {
            bi.kind = bi.model.empty() ? BK_NOMODEL_SKIP : BK_RENDER;
        } else {
            bi.kind = BK_UNKNOWN;
        }
        if (t == tag("LIGH")) bi.ref_flags |= OSK_REFF_LIGHT;
        if (t == tag("DOOR")) bi.ref_flags |= OSK_REFF_DOOR;
        if (t == tag("ACTI") || t == tag("TACT")) bi.ref_flags |= OSK_REFF_ACTIVATOR;
        if (t == tag("CONT")) bi.ref_flags |= OSK_REFF_CONTAINER;
        if (t == tag("TREE") || t == tag("FLOR")) bi.ref_flags |= OSK_REFF_FLORA;
    }
    return &(bases_[fid] = bi);
}

bool decode_ref(const esm::LoadOrder &lo, const Record &r, const RecordData &d, BaseCache &bases, RefOut &ro) {
    f32 data[6];
    if (!d.get(tag("DATA"), data)) return false;
    ro.rec = &r;
    ro.is_map_marker = d.find(tag("XMRK")) != nullptr;
    if (ro.is_map_marker) {
        ro.marker_name = lo.lstring(r, d, tag("FULL"));
        if (const auto *s = d.find(tag("TNAM")); s && s->size >= 1) ro.marker_type = s->data[0];
    }
    u32 base_local = 0;
    d.get(tag("NAME"), base_local);
    ro.r.form_id = r.form_id;
    ro.r.base_form_id = lo.resolve(r.plugin, base_local);
    ro.base = bases.get(ro.r.base_form_id);
    std::memcpy(ro.r.pos, data, 12);
    std::memcpy(ro.r.rot, data + 3, 12);
    f32 scale = 1.f;
    d.get(tag("XSCL"), scale);
    ro.r.scale = scale;
    u16 fl = ro.base->ref_flags;
    if (r.flags & esm::REC_PERSISTENT) fl |= OSK_REFF_PERSISTENT;
    if (r.flags & esm::REC_INITIALLY_DISABLED) fl |= OSK_REFF_DISABLED;
    if (r.flags & esm::REC_VISIBLE_DISTANT) fl |= OSK_REFF_VISIBLE_DISTANT;
    if (ro.is_map_marker) fl |= OSK_REFF_MARKER;
    if (const auto *s = d.find(tag("XESP")); s && s->size >= 4) {
        ro.enable_parent = true;
        ro.enable_parent_form = lo.resolve(r.plugin, rd32(s->data));
        ro.enable_parent_flags = s->size >= 5 ? s->data[4] : 0;
        fl |= OSK_REFF_ENABLE_PARENT;
    }
    ro.r.flags = fl;
    world::skyrim_ref_matrix(ro.r.pos, ro.r.rot, scale, ro.r.world);
    ro.r.mesh_index = 0xFFFF;
    if (ro.base->is_light) {
        const BaseInfo &b = *ro.base;
        ro.has_light = true;
        ro.light.form_id = r.form_id;
        std::memcpy(ro.light.pos, ro.r.pos, 12);
        f32 rad = (f32)b.light_radius;
        f32 xrds;
        // XRDS is an offset on the base radius: a quarter of Skyrim.esm's 10,810 are negative and base + XRDS is never
        // below 49, while read as the radius itself the fire pit of the Riverwood inn got 9.7 units (base 512).
        if (d.get(tag("XRDS"), xrds)) rad = std::fmax(rad + xrds, 0.f);
        ro.light.radius = rad;
        ro.light.color[0] = b.light_color[0];
        ro.light.color[1] = b.light_color[1];
        ro.light.color[2] = b.light_color[2];
        ro.light.color[3] = (u8)(b.light_flags & 0xFF);
        ro.light.fade = b.light_fade;
        OskCellLightExt &x = ro.light_ext;
        x.form_id = r.form_id;
        x.base_form_id = ro.r.base_form_id;
        x.flags = b.light_flags;
        x.base_radius = (f32)b.light_radius;
        x.falloff_exponent = b.light_falloff;
        x.fov = b.light_fov;
        x.near_clip = b.light_near_clip;
        x.flicker_period_inv = b.light_flicker_period_inv;
        x.intensity_amplitude = b.light_intensity_amp;
        x.movement_amplitude = b.light_movement_amp;
        x.fade = b.light_fade;
        x.has_mesh = b.model.empty() ? 0 : 1;
        if (const auto *s = d.find(tag("XLIG")); s && s->size >= 16) {
            x.fov_offset = rdf(s->data);
            x.fade += rdf(s->data + 4);
            x.end_distance_cap = rdf(s->data + 8);
            x.shadow_depth_bias = rdf(s->data + 12);
        }
        ro.light.fade = x.fade;
    }
    if (const auto *s = d.find(tag("XTEL")); s && s->size >= 28) {
        ro.has_tel = true;
        ro.tel_door = lo.resolve(r.plugin, rd32(s->data));
        std::memcpy(ro.tel_pos, s->data + 4, 12);
        std::memcpy(ro.tel_rot, s->data + 16, 12);
        if (s->size >= 32) ro.tel_flags = rd32(s->data + 28);
    }
    if (const auto *s = d.find(tag("XLOC")); s) {
        ro.locked = true;
        if (s->size >= 1) ro.lock_level = s->data[0];
        if (s->size >= 8) ro.lock_key = lo.resolve(r.plugin, rd32(s->data + 4));
        if (s->size >= 9) ro.lock_flags = s->data[8];
    }
    for (const auto &s : d.subs()) {
        if (s.type != tag("XLKR")) continue;
        if (s.size >= 8)
            ro.linked_refs.emplace_back(lo.resolve(r.plugin, rd32(s.data)), lo.resolve(r.plugin, rd32(s.data + 4)));
        else if (s.size >= 4)
            ro.linked_refs.emplace_back(0u, lo.resolve(r.plugin, rd32(s.data)));
    }
    if (const auto *s = d.find(tag("XPRM")); s && s->size >= 12) {
        ro.has_prim = true;
        std::memcpy(ro.prim_bounds, s->data, 12);
        if (s->size >= 32) ro.prim_type = rd32(s->data + 28);
    }
    if (const auto *s = d.find(tag("XMBO")); s && s->size >= 12) {
        ro.has_mbo = true;
        std::memcpy(ro.mbo_bounds, s->data, 12);
    }
    // A room marker (STAT 0000001f) is a room with or without XRMR: the game leaves the count out when the room has no
    // lighting of its own and no linked rooms (1,494 of Skyrim.esm's 3,441 rooms), and its portals name it all the same.
    if (ro.r.base_form_id == 0x1F || d.find(tag("XRMR"))) {
        ro.has_room = true;
        if (const auto *s = d.find(tag("LNAM")); s && s->size >= 4) ro.room_lighting = lo.resolve(r.plugin, rd32(s->data));
        for (const auto &s : d.subs())
            if (s.type == tag("XLRM"))
                for (u32 i = 0; i + 4 <= s.size; i += 4) ro.linked_rooms.push_back(lo.resolve(r.plugin, rd32(s.data + i)));
    }
    if (const auto *s = d.find(tag("XPOD")); s && s->size >= 8) {
        ro.has_portal = true;
        ro.portal_from = lo.resolve(r.plugin, rd32(s->data));
        ro.portal_to = lo.resolve(r.plugin, rd32(s->data + 4));
    }
    return true;
}

void serialize_cell(OskCellHeader &ch, std::vector<RefOut *> &rlist, const world::MeshPakBounds &bounds,
                    f32 placeholder_radius, f32 bmin[3], f32 bmax[3], world::CellStats &cs, Accum &acc,
                    std::vector<u8> &outb) {
    std::sort(rlist.begin(), rlist.end(), [](const RefOut *a, const RefOut *b) { return a->r.form_id < b->r.form_id; });
    std::vector<std::string> mesh_paths;
    std::unordered_map<std::string, u16> mesh_slot;
    std::vector<OskCellRef> crefs;
    std::vector<OskCellLight> clights;
    for (RefOut *ro : rlist) {
        const BaseInfo &b = *ro->base;
        acc.base_type_hist[esm::tag_str(b.type ? b.type : tag("????"))]++;
        cs.refs++;
        if (ro->r.flags & OSK_REFF_DISABLED) cs.disabled++;
        if (ro->r.flags & OSK_REFF_PERSISTENT) cs.persistent++;
        if (ro->has_light) {
            ro->light_ext.ref_index = (u16)crefs.size();
            clights.push_back(ro->light);
            cs.lights++;
            acc.light_total++;
        }
        if (b.kind == BK_RENDER && !b.model.empty() && bounds.nonrender(osk_path_key(b.model.c_str()))) {
            ro->r.flags |= OSK_REFF_MARKER;  // every shape of the model is editor-only (osk-mesh meshes_nonrender.txt)
            acc.meshes.insert(b.model);      // stay in *_meshes_needed so the next osk-mesh run re-lists it
        }
        bool marker = (ro->r.flags & OSK_REFF_MARKER) != 0;
        if (marker) { cs.markers++; acc.marker_total++; }
        else if (b.kind == BK_UNKNOWN) {
            cs.unknown_base++; acc.unknown_total++;
            acc.unknown_hist[b.type ? esm::tag_str(b.type) : "<missing base>"]++;
        } else if (b.kind == BK_NOMODEL_SKIP) { cs.no_model++; acc.no_model_total++; acc.nomodel_hist[esm::tag_str(b.type)]++; }
        OskCellRef cr = ro->r;
        bool renderable = !marker && b.kind == BK_RENDER;
        if (renderable) {
            auto it = mesh_slot.find(b.model);
            u16 slot;
            if (it == mesh_slot.end()) {
                slot = (u16)mesh_paths.size();
                mesh_paths.push_back(b.model);
                mesh_slot[b.model] = slot;
            } else {
                slot = it->second;
            }
            cr.mesh_index = slot;
            acc.meshes.insert(b.model);
            cs.rendered++;
        }
        f32 sp[4];
        if (renderable && bounds.loaded() && bounds.sphere(osk_path_key(b.model.c_str()), sp)) {
            f32 c[3];
            world::xform_point(cr.world, sp, c);
            cr.sphere[0] = c[0]; cr.sphere[1] = c[1]; cr.sphere[2] = c[2];
            cr.sphere[3] = sp[3] * std::fabs(cr.scale);
        } else {
            cr.sphere[0] = cr.pos[0]; cr.sphere[1] = cr.pos[1]; cr.sphere[2] = cr.pos[2];
            cr.sphere[3] = renderable ? placeholder_radius * std::fabs(cr.scale) : 0.f;
            if (renderable) { cr.flags |= OSK_REFF_SPHERE_ESTIMATED; acc.estimated_total++; }
        }
        if (renderable) {
            for (int k = 0; k < 3; k++) {
                bmin[k] = std::min(bmin[k], cr.sphere[k] - cr.sphere[3]);
                bmax[k] = std::max(bmax[k], cr.sphere[k] + cr.sphere[3]);
            }
        }
        ro->r = cr;  // keep final flags/sphere/mesh_index for side tables and validation
        crefs.push_back(cr);
        if (acc.want_csv)
            appendf(acc.refs_csv, "0x%08X,0x%08X,%s,%s,%d,%d,0x%04X,%s,%.3f,%.3f,%.3f,%.6f,%.6f,%.6f,%.4f\n", cr.form_id,
                    cr.base_form_id, b.type ? esm::tag_str(b.type).c_str() : "", b.edid.c_str(), cs.gx, cs.gy, cr.flags,
                    renderable ? b.model.c_str() : "", cr.pos[0], cr.pos[1], cr.pos[2], cr.rot[0], cr.rot[1], cr.rot[2],
                    cr.scale);
    }
    if (bmin[2] > bmax[2]) { bmin[2] = ch.water_height; bmax[2] = ch.water_height; }
    for (int k = 0; k < 2; k++)
        if (bmin[k] > bmax[k]) { bmin[k] = 0; bmax[k] = 0; }
    std::memcpy(ch.bounds_min, bmin, 12);
    std::memcpy(ch.bounds_max, bmax, 12);
    cs.z_min = bmin[2];
    cs.z_max = bmax[2];
    cs.meshes = (int)mesh_paths.size();

    size_t off = align_up(sizeof(OskCellHeader), 16);
    ch.ref_count = (u32)crefs.size();
    ch.ref_offset = (u32)off;
    off += crefs.size() * sizeof(OskCellRef);
    off = align_up(off, 16);
    ch.mesh_count = (u32)mesh_paths.size();
    ch.mesh_offset = (u32)off;
    off += mesh_paths.size() * 8;
    off = align_up(off, 16);
    ch.light_count = (u32)clights.size();
    ch.light_offset = (u32)off;
    off += clights.size() * sizeof(OskCellLight);
    outb.assign(align_up(off, 16), 0);
    std::memcpy(outb.data(), &ch, sizeof ch);
    if (!crefs.empty()) std::memcpy(outb.data() + ch.ref_offset, crefs.data(), crefs.size() * sizeof(OskCellRef));
    for (size_t i = 0; i < mesh_paths.size(); i++) {
        u64 k = osk_path_key(mesh_paths[i].c_str());
        std::memcpy(outb.data() + ch.mesh_offset + i * 8, &k, 8);
    }
    if (!clights.empty()) std::memcpy(outb.data() + ch.light_offset, clights.data(), clights.size() * sizeof(OskCellLight));
    // [v1.4] XESP enable parents (refs are stored in rlist order, sorted by form id)
    std::vector<OskCellEnableParent> eps;
    for (size_t i = 0; i < rlist.size(); i++) {
        const RefOut *ro = rlist[i];
        if (!ro->enable_parent) continue;
        OskCellEnableParent ep{};
        ep.ref_index = (u32)i;
        ep.parent_form_id = ro->enable_parent_form;
        ep.flags = ro->enable_parent_flags;
        ep.parent_ref_index = 0xFFFFFFFFu;
        auto it = std::lower_bound(rlist.begin(), rlist.end(), ep.parent_form_id,
                                   [](const RefOut *a, u32 f) { return a->r.form_id < f; });
        if (it != rlist.end() && (*it)->r.form_id == ep.parent_form_id) {
            ep.parent_ref_index = (u32)(it - rlist.begin());
            acc.enable_parent_same_cell++;
        }
        acc.enable_parent_total++;
        if (ep.flags & OSK_ENABLE_PARENT_OPPOSITE) acc.enable_parent_opposite++;
        eps.push_back(ep);
    }
    ch.enable_parent_count = (u32)eps.size();
    ch.enable_parent_offset = 0;
    if (!eps.empty()) {
        size_t eoff = outb.size();  // already 16-aligned
        ch.enable_parent_offset = (u32)eoff;
        outb.resize(align_up(eoff + eps.size() * sizeof(OskCellEnableParent), 16), 0);
        std::memcpy(outb.data() + eoff, eps.data(), eps.size() * sizeof(OskCellEnableParent));
    }
    std::memcpy(outb.data(), &ch, sizeof ch);
}

// ---------------------------------------------------------------------------------------------
void decode_xcll(const u8 *p, u32 n, OskCellLighting &o) {
    auto col = [&](u32 off, u8 *dst) { if (off + 4 <= n) std::memcpy(dst, p + off, 4); };
    auto fl = [&](u32 off, f32 &dst) { if (off + 4 <= n) dst = rdf(p + off); };
    col(0, o.ambient);
    col(4, o.directional);
    col(8, o.fog_near_color);
    fl(12, o.fog_near);
    fl(16, o.fog_far);
    if (n >= 28) {
        s32 rxy, rz;
        std::memcpy(&rxy, p + 20, 4);
        std::memcpy(&rz, p + 24, 4);
        o.directional_rot[0] = (f32)(rxy * M_PI / 180.0);
        o.directional_rot[1] = (f32)(rz * M_PI / 180.0);
    }
    fl(28, o.directional_fade);
    fl(32, o.fog_clip);
    fl(36, o.fog_power);
    if (n >= 64) std::memcpy(o.dalc, p + 40, 24);
    col(64, o.specular);
    fl(68, o.fresnel_power);
    col(72, o.fog_far_color);
    fl(76, o.fog_max);
    fl(80, o.light_fade_begin);
    fl(84, o.light_fade_end);
    if (n >= 92) o.inherit_flags = rd32(p + 88);
}

void resolve_lighting(const esm::LoadOrder &lo, const Record &cell, const RecordData &d, OskCellLighting &out,
                      std::string *note) {
    out = OskCellLighting{};
    OskCellLighting cl{}, tl{};
    const auto *xcll = d.find(tag("XCLL"));
    if (xcll) {
        decode_xcll(xcll->data, xcll->size, cl);
        out.source |= OSK_LIGHTING_SRC_XCLL;
    }
    u32 ltmp = 0;
    if (const auto *s = d.find(tag("LTMP")); s && s->size >= 4) ltmp = lo.resolve(cell.plugin, rd32(s->data));
    out.template_form_id = ltmp;
    bool have_t = false;
    if (ltmp) {
        const Record *tr = lo.winner(ltmp);
        RecordData td;
        if (tr && tr->type == tag("LGTM") && lo.read(*tr, td)) {
            if (const auto *s = td.find(tag("DATA"))) { decode_xcll(s->data, s->size, tl); have_t = true; }
            // LGTM keeps directional ambient + specular + fresnel in DALC (32 B) instead of DATA @40..71.
            if (const auto *s = td.find(tag("DALC")); s && s->size >= 24) {
                std::memcpy(tl.dalc, s->data, 24);
                if (s->size >= 28) std::memcpy(tl.specular, s->data + 24, 4);
                if (s->size >= 32) tl.fresnel_power = rdf(s->data + 28);
            }
            tl.inherit_flags = 0;
        }
    }
    // Inheritance: without XCLL everything comes from the template; with XCLL only the flagged groups.
    u32 inh = xcll ? cl.inherit_flags : 0xFFFFFFFFu;
    if (!xcll && !have_t) {
        out.source |= OSK_LIGHTING_SRC_NONE;
        if (ltmp) out.source |= OSK_LIGHTING_SRC_TEMPLATE_MISSING;
        if (note) *note = "no XCLL and no usable template";
        return;
    }
    OskCellLighting r = xcll ? cl : tl;
    if (inh && !have_t) {
        out.source |= OSK_LIGHTING_SRC_TEMPLATE_MISSING;
    } else if (inh && have_t) {
        bool used = false;
        auto take = [&](u32 bit) { bool t = (inh & bit) != 0; used |= t; return t; };
        if (take(OSK_LINHERIT_AMBIENT)) { std::memcpy(r.ambient, tl.ambient, 4); std::memcpy(r.dalc, tl.dalc, 24); }
        if (take(OSK_LINHERIT_DIRECTIONAL)) std::memcpy(r.directional, tl.directional, 4);
        if (take(OSK_LINHERIT_FOG_COLOR)) { std::memcpy(r.fog_near_color, tl.fog_near_color, 4); std::memcpy(r.fog_far_color, tl.fog_far_color, 4); }
        if (take(OSK_LINHERIT_FOG_NEAR)) r.fog_near = tl.fog_near;
        if (take(OSK_LINHERIT_FOG_FAR)) r.fog_far = tl.fog_far;
        if (take(OSK_LINHERIT_DIR_ROTATION)) { r.directional_rot[0] = tl.directional_rot[0]; r.directional_rot[1] = tl.directional_rot[1]; }
        if (take(OSK_LINHERIT_DIR_FADE)) r.directional_fade = tl.directional_fade;
        if (take(OSK_LINHERIT_CLIP_DISTANCE)) r.fog_clip = tl.fog_clip;
        if (take(OSK_LINHERIT_FOG_POWER)) r.fog_power = tl.fog_power;
        if (take(OSK_LINHERIT_FOG_MAX)) r.fog_max = tl.fog_max;
        if (take(OSK_LINHERIT_LIGHT_FADE)) { r.light_fade_begin = tl.light_fade_begin; r.light_fade_end = tl.light_fade_end; }
        if (used) out.source |= OSK_LIGHTING_SRC_TEMPLATE;
    }
    u32 src = out.source;
    out = r;
    out.inherit_flags = xcll ? cl.inherit_flags : 0;
    out.source = src;
    out.template_form_id = ltmp;
}

// ---------------------------------------------------------------------------------------------
const CellIndex::Info &CellIndex::get(u32 fid) {
    auto it = cache_.find(fid);
    if (it != cache_.end()) return it->second;
    Info inf;
    const Record *r = lo_.winner(fid);
    RecordData d;
    if (r && r->type == tag("CELL") && lo_.read(*r, d)) {
        inf.found = true;
        inf.edid = d.zstring(tag("EDID"));
        inf.world = r->parent_world;
        u8 df = 0;
        if (const auto *s = d.find(tag("DATA")); s && s->size >= 1) df = s->data[0];
        inf.interior = r->parent_world == 0 || (df & 1);
        const auto *x = d.find(tag("XCLC"));
        if (!inf.interior) {
            if (!x || x->size < 8 || (r->flags & esm::REC_PERSISTENT)) {
                inf.persistent = true;
            } else {
                s32 gx, gy;
                std::memcpy(&gx, x->data, 4);
                std::memcpy(&gy, x->data + 4, 4);
                inf.gx = gx;
                inf.gy = gy;
            }
        }
    }
    return cache_[fid] = inf;
}

bool build_cell_ext(const esm::LoadOrder &lo, CellIndex &cells, u64 cell_key, const OskCellHeader &ch,
                    const Record *cell_rec, const RecordData *cd, const OskCellLighting &lighting,
                    const std::vector<RefOut *> &refs, bool always, std::vector<u8> &outb, DoorStats &ds,
                    std::vector<OskDoorLink> *links_out) {
    outb.clear();
    std::vector<OskDoorLink> doors;
    std::vector<OskCellLightExt> lights;
    std::vector<OskCellPrim> prims;
    std::vector<u32> list;
    for (size_t i = 0; i < refs.size(); i++) {
        const RefOut &ro = *refs[i];
        if (ro.has_light) lights.push_back(ro.light_ext);
        if (ro.has_tel) {
            OskDoorLink dl{};
            dl.ref_form_id = ro.r.form_id;
            dl.ref_index = (u16)std::min<size_t>(i, 0xFFFF);
            dl.dest_door_form_id = ro.tel_door;
            std::memcpy(dl.dest_pos, ro.tel_pos, 12);
            std::memcpy(dl.dest_rot, ro.tel_rot, 12);
            if (ro.tel_flags & 1) dl.flags |= OSK_DOORLINK_NO_ALARM;
            if (ro.locked) dl.flags |= OSK_DOORLINK_LOCKED;
            const Record *dr = ro.tel_door ? lo.winner(ro.tel_door) : nullptr;
            const CellIndex::Info *ci = dr && dr->parent_cell ? &cells.get(dr->parent_cell) : nullptr;
            if (!dr || !ci || !ci->found) {
                dl.flags |= OSK_DOORLINK_DEST_UNRESOLVED;
                ds.unresolved++;
            } else {
                dl.dest_cell_form_id = dr->parent_cell;
                if (ci->interior) {
                    dl.flags |= OSK_DOORLINK_DEST_INTERIOR;
                    dl.dest_cell_key = interior_cell_key(dr->parent_cell);
                    ds.to_interior++;
                } else {
                    // The cell that must be streamed is the one containing the arrival point; for doors placed in a
                    // world's persistent cell that is the only usable grid.
                    int gx = world::grid_of(ro.tel_pos[0]), gy = world::grid_of(ro.tel_pos[1]);
                    if (ci->persistent) { dl.flags |= OSK_DOORLINK_DEST_PERSISTENT_CELL; ds.persistent_dest++; }
                    dl.dest_world_form_id = ci->world;
                    dl.dest_grid_x = (s16)gx;
                    dl.dest_grid_y = (s16)gy;
                    dl.dest_cell_key = exterior_cell_key(ci->world, gx, gy);
                    ds.to_exterior++;
                }
            }
            ds.links++;
            doors.push_back(dl);
        }
        u8 kind = 0;
        if (ro.has_room) kind = OSK_PRIM_ROOM;
        else if (ro.has_portal) kind = OSK_PRIM_PORTAL;
        else if (ro.base && ro.base->edid == "PlaneMarker") kind = OSK_PRIM_PLANE;
        else if (ro.has_mbo) kind = OSK_PRIM_MULTIBOUND;
        else if (ro.has_prim) kind = OSK_PRIM_OTHER;
        if (kind) {
            OskCellPrim p{};
            p.ref_form_id = ro.r.form_id;
            p.ref_index = (u16)std::min<size_t>(i, 0xFFFF);
            p.kind = kind;
            p.prim_type = (u8)ro.prim_type;
            p.base_form_id = ro.r.base_form_id;
            if (ro.has_prim) std::memcpy(p.extents, ro.prim_bounds, 12);
            else if (ro.has_mbo) std::memcpy(p.extents, ro.mbo_bounds, 12);
            std::memcpy(p.world, ro.r.world, sizeof p.world);
            if (kind == OSK_PRIM_ROOM) {
                p.link_a = (u32)list.size();
                p.link_b = (u32)ro.linked_rooms.size();
                list.insert(list.end(), ro.linked_rooms.begin(), ro.linked_rooms.end());
                p.aux = ro.room_lighting;
            } else if (kind == OSK_PRIM_PORTAL) {
                p.link_a = ro.portal_from;
                p.link_b = ro.portal_to;
            }
            prims.push_back(p);
        }
    }
    std::sort(doors.begin(), doors.end(), [](const OskDoorLink &a, const OskDoorLink &b) { return a.ref_form_id < b.ref_form_id; });
    if (links_out) *links_out = doors;
    if (!always && doors.empty() && prims.empty() && lights.empty()) return false;

    OskCellExtHeader h{};
    h.magic = OSK_CELLX_MAGIC;
    h.version = OSK_CELLX_VERSION;
    h.flags = ch.flags;
    h.cell_key = cell_key;
    h.cell_form_id = ch.form_id;
    h.world_form_id = ch.world_form_id;
    h.lighting = lighting;
    if (cd) {
        auto f = [&](const char (&t)[5]) -> u32 {
            const auto *s = cd->find(tag(t));
            return s && s->size >= 4 ? lo.resolve(cell_rec->plugin, rd32(s->data)) : 0;
        };
        h.acoustic_space = f("XCAS");
        h.music_type = f("XCMO");
        h.image_space = f("XCIM");
        h.encounter_zone = f("XEZN");
        h.location = f("XLCN");
        h.water_form = f("XCWT");
        h.owner = f("XOWN");
        if (const auto *s = cd->find(tag("DATA")); s && s->size >= 1) {
            h.cell_data_flags = s->data[0];
            if (s->size >= 2) h.cell_data_flags |= (u32)s->data[1] << 8;
        }
    }
    size_t off = align_up(sizeof h, 16);
    h.door_count = (u32)doors.size();
    h.door_offset = (u32)off;
    off = align_up(off + doors.size() * sizeof(OskDoorLink), 16);
    h.light_count = (u32)lights.size();
    h.light_offset = (u32)off;
    off = align_up(off + lights.size() * sizeof(OskCellLightExt), 16);
    h.prim_count = (u32)prims.size();
    h.prim_offset = (u32)off;
    off = align_up(off + prims.size() * sizeof(OskCellPrim), 16);
    h.list_count = (u32)list.size();
    h.list_offset = (u32)off;
    off = align_up(off + list.size() * 4, 16);
    outb.assign(off, 0);
    std::memcpy(outb.data(), &h, sizeof h);
    if (!doors.empty()) std::memcpy(outb.data() + h.door_offset, doors.data(), doors.size() * sizeof(OskDoorLink));
    if (!lights.empty()) std::memcpy(outb.data() + h.light_offset, lights.data(), lights.size() * sizeof(OskCellLightExt));
    if (!prims.empty()) std::memcpy(outb.data() + h.prim_offset, prims.data(), prims.size() * sizeof(OskCellPrim));
    if (!list.empty()) std::memcpy(outb.data() + h.list_offset, list.data(), list.size() * 4);
    return true;
}

}  // namespace cell
}  // namespace osk
