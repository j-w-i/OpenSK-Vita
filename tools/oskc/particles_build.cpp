// T-PARTICLES: NIF particle systems -> OSPS emitters. See particles_build.h and osk/particles.h for the rules.
#include "particles_build.h"

#include "matanim.h"
#include "mesh.h"
#include "util.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdlib>

namespace oska {

namespace {

void m34_mul(const f32 *a, const f32 *b, f32 *r) {
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) r[i * 4 + j] = a[i * 4] * b[j] + a[i * 4 + 1] * b[4 + j] + a[i * 4 + 2] * b[8 + j];
        r[i * 4 + 3] = a[i * 4] * b[3] + a[i * 4 + 1] * b[7] + a[i * 4 + 2] * b[11] + a[i * 4 + 3];
    }
}
void m34_point(const f32 *m, const f32 *p, f32 *o) {
    for (int i = 0; i < 3; i++) o[i] = m[i * 4] * p[0] + m[i * 4 + 1] * p[1] + m[i * 4 + 2] * p[2] + m[i * 4 + 3];
}
void m34_dir(const f32 *m, const f32 *p, f32 *o) {
    for (int i = 0; i < 3; i++) o[i] = m[i * 4] * p[0] + m[i * 4 + 1] * p[1] + m[i * 4 + 2] * p[2];
}
f32 m34_scale(const f32 *m) {  // mean column length (uniform scale in NIF)
    f32 s = 0;
    for (int j = 0; j < 3; j++) s += std::sqrt(m[j] * m[j] + m[4 + j] * m[4 + j] + m[8 + j] * m[8 + j]);
    return s / 3.f;
}
f32 len3(const f32 *v) { return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); }
bool finite_all(const f32 *v, int n) {
    for (int i = 0; i < n; i++) if (!std::isfinite(v[i])) return false;
    return true;
}
u16 unorm16(f32 v) { return (u16)std::lround(std::max(0.f, std::min(1.f, v)) * 65535.f); }

}  // namespace

void PsysBuildStats::add(const PsysBuildStats &o) {
    systems += o.systems;
    converted += o.converted;
    for (auto &kv : o.skipped) skipped[kv.first] += kv.second;
    for (auto &kv : o.unhandled) unhandled[kv.first] += kv.second;
    for (auto &kv : o.emitters) emitters[kv.first] += kv.second;
    for (auto &kv : o.modifiers) modifiers[kv.first] += kv.second;
    birth_keyed += o.birth_keyed;
    vis_keyed += o.vis_keyed;
    burst += o.burst;
    subtex += o.subtex;
    addon += o.addon;
}

bool psys_convert(const NifParticleSystem &ps, const f32 place[12], bool addon, PsysEmitterOut &out, std::string &why,
                  PsysBuildStats &st) {
    st.systems++;
    out = PsysEmitterOut();
    OskPsysEmitter &e = out.e;
    auto skip = [&](const std::string &w) {
        why = w;
        st.skipped[w]++;
        return false;
    };
    if (ps.emitter_type.empty()) return skip("no active emitter");
    if (!ps.has_shader || ps.mat.kind != NifMaterial::EFFECT) return skip("no BSEffectShaderProperty");
    // ---- birth rate / visibility ----
    f32 rate = 0;
    std::vector<OskMatAnimKey> keys;
    if (ps.has_birth) {
        bool resampled = false, raised = false;
        if (ps.birth.key_count && sample_shader_anim(ps.birth, false, 0.05f, OSK_PSYS_MAX_BIRTH_KEYS, keys, &resampled, &raised)) {
            for (const auto &k : keys) rate = std::max(rate, k.value[0]);
            if (keys.size() <= 1) {
                rate = keys.empty() ? 0.f : keys[0].value[0];
                keys.clear();
            }
        } else if (ps.birth.value[0] > -1e30f && std::isfinite(ps.birth.value[0])) {
            rate = ps.birth.value[0];
        }
    }
    if (!(rate > 0.f)) return skip("birth rate 0 (no emitter controller / zero keys)");
    if (ps.vis_keys.empty() && ps.vis_value == 0) return skip("emitter visibility off");
    // ---- material ----
    {
        MeshOptions mo;
        MeshStats ms;
        std::vector<std::string> tex;
        out.mat = build_material(ps.mat, true, false, mo, tex, ms);
        out.mat.flags |= OSK_MAT_VERTEX_COLOR | OSK_MAT_VERTEX_ALPHA | OSK_MAT_TWO_SIDED | OSK_MAT_NO_ZWRITE;
        out.mat.flags &= ~(u32)(OSK_MAT_EFFECT_FALLOFF | OSK_MAT_DECAL); /* billboards face the camera: no view falloff */
        std::memset(out.mat.specular, 0, sizeof out.mat.specular);
        if (!(out.mat.flags & (OSK_MAT_ALPHA_BLEND | OSK_MAT_ALPHA_TEST))) {
            out.mat.flags |= OSK_MAT_ALPHA_BLEND;  // no NiAlphaProperty: Skyrim still blends particles [INF]
            out.mat.blend_src = 6;
            out.mat.blend_dst = 7;
            out.notes.push_back("no NiAlphaProperty: alpha blend assumed");
        }
        if (!out.mat.diffuse_key) return skip("effect shader without a source texture");
        for (auto &t : tex)
            if (std::find(out.textures.begin(), out.textures.end(), t) == out.textures.end()) out.textures.push_back(t);
    }
    // ---- frames ----
    f32 ew[12];
    m34_mul(place, ps.emitter_world, ew);
    std::memcpy(e.xform, ew, sizeof e.xform);
    const f32 sys_scale = m34_scale(ps.world) * m34_scale(place);  // particle sizes / speeds live in system space
    // ---- emitter ----
    const std::string &et = ps.emitter_type;
    st.emitters[et]++;
    if (et == "NiPSysBoxEmitter") e.shape = OSK_PSYS_SHAPE_BOX;
    else if (et == "NiPSysSphereEmitter") e.shape = OSK_PSYS_SHAPE_SPHERE;
    else if (et == "NiPSysCylinderEmitter") e.shape = OSK_PSYS_SHAPE_CYLINDER;
    else if (et == "NiPSysMeshEmitter") e.shape = ps.mesh_points.empty() ? OSK_PSYS_SHAPE_POINT : OSK_PSYS_SHAPE_MESH;
    for (int k = 0; k < 3; k++) e.dims[k] = ps.dims[k];
    if (e.shape == OSK_PSYS_SHAPE_MESH) {
        // at most 64 points, evenly picked; mesh emitters keep their points in mesh space (xform = identity)
        const size_t n = ps.mesh_points.size() / 3, take = std::min<size_t>(n, 64);
        for (size_t i = 0; i < take; i++) {
            size_t j = take == n ? i : (i * n) / take;
            f32 p[3];
            m34_point(place, &ps.mesh_points[j * 3], p);
            f32 w = 0.f;
            if (ps.mesh_velocity_type == 0 && ps.mesh_normals.size() == ps.mesh_points.size()) {
                f32 nn[3];
                m34_dir(place, &ps.mesh_normals[j * 3], nn);
                const f32 l = len3(nn);
                s8 b[4] = {0, 0, 127, 0};
                if (l > 1e-6f) for (int k = 0; k < 3; k++) b[k] = (s8)std::lround(nn[k] / l * 127.f);
                std::memcpy(&w, b, 4);
                e.flags |= OSK_PSYS_F_NORMALS;
            }
            out.points.insert(out.points.end(), {p[0], p[1], p[2], w});
        }
        std::memcpy(e.xform, place, sizeof e.xform);  // points are placed already; the frame only orients velocity
        if (ps.mesh_velocity_type == 2) {
            // NI_VELOCITY_USE_DIRECTION: the particles leave along the emitter's Emission Axis (declination spreads them
            // about it), not along the frame's Z (issue #4: the dragon breath's flame array rose as a cloud). The frame's
            // Z becomes the axis.
            f32 a[3];
            m34_dir(place, ps.mesh_axis, a);
            const f32 l = len3(a);
            if (l > 1e-6f) {
                for (f32 &v : a) v /= l;
                f32 h[3] = {0.f, 0.f, 1.f};
                if (std::fabs(a[2]) > 0.9f) h[0] = 1.f, h[2] = 0.f;
                f32 x[3] = {h[1] * a[2] - h[2] * a[1], h[2] * a[0] - h[0] * a[2], h[0] * a[1] - h[1] * a[0]};
                const f32 lx = len3(x);
                for (f32 &v : x) v /= lx;
                const f32 y[3] = {a[1] * x[2] - a[2] * x[1], a[2] * x[0] - a[0] * x[2], a[0] * x[1] - a[1] * x[0]};
                for (int r = 0; r < 3; r++) e.xform[r * 4 + 0] = x[r], e.xform[r * 4 + 1] = y[r], e.xform[r * 4 + 2] = a[r];
            }
            char buf[96];
            std::snprintf(buf, sizeof buf, "mesh emitter: along its emission axis (%.2f %.2f %.2f)", (double)ps.mesh_axis[0],
                          (double)ps.mesh_axis[1], (double)ps.mesh_axis[2]);
            out.notes.push_back(buf);
        }
        e.point_count = (u32)take;
        if (ps.mesh_velocity_type != 2 && !(e.flags & OSK_PSYS_F_NORMALS)) out.notes.push_back("mesh emitter: velocity from declination (normals not kept)");
    }
    e.speed = ps.speed * sys_scale;
    e.speed_var = ps.speed_var * sys_scale;
    e.decl = ps.decl;
    e.decl_var = ps.decl_var;
    e.planar = ps.planar;
    e.planar_var = ps.planar_var;
    e.radius = ps.radius * sys_scale;
    e.radius_var = ps.radius_var * sys_scale;
    e.life = ps.life;
    e.life_var = ps.life_var;
    if (!(e.life > 0.f)) return skip("life span 0");
    if (!(e.radius > 0.f)) return skip("particle radius 0");
    // ---- birth keys ----
    e.birth_rate = rate;
    e.birth_cycle = (u8)ps.birth.cycle();
    e.birth_freq = ps.birth.frequency > 0.f ? ps.birth.frequency : 1.f;
    e.birth_start = ps.birth.start;
    e.birth_stop = ps.birth.stop;
    if (!keys.empty()) {
        e.birth_key_count = (u8)keys.size();
        for (size_t i = 0; i < keys.size(); i++) {
            e.birth_keys[i][0] = keys[i].time;
            e.birth_keys[i][1] = std::max(0.f, keys[i].value[0]);
        }
        st.birth_keyed++;
        if (e.birth_cycle == 2) {
            e.flags |= OSK_PSYS_F_BURST;
            st.burst++;
        }
    }
    if (!ps.vis_keys.empty()) {
        size_t n = std::min<size_t>(ps.vis_keys.size(), 4);
        e.vis_key_count = (u8)n;
        for (size_t i = 0; i < n; i++) {
            e.vis_keys[i][0] = ps.vis_keys[i].first;
            e.vis_keys[i][1] = ps.vis_keys[i].second ? 1.f : 0.f;
        }
        bool any_on = false;
        for (auto &k : ps.vis_keys) any_on |= k.second != 0;
        if (!any_on) return skip("emitter visibility keys never on");
        bool all_on = true;
        for (size_t i = 0; i < n; i++) all_on &= e.vis_keys[i][1] > 0.5f;
        if (!all_on) {
            e.flags |= OSK_PSYS_F_VIS_KEYS;
            st.vis_keyed++;
        } else {
            e.vis_key_count = 0;
        }
        if (ps.vis_keys.size() > 4) out.notes.push_back("more than 4 visibility keys: first 4 kept");
    }
    // ---- colour ----
    for (int k = 0; k < 4; k++) e.color0[k] = ps.init_color[k];
    if (ps.simple_color) {
        e.flags |= OSK_PSYS_F_SIMPLE_COLOR;
        e.fade_in = ps.fade_in;
        e.fade_out = ps.fade_out;
        for (int k = 0; k < 4; k++) e.color_t[k] = ps.color_t[k];
        // monotone breakpoints (the runtime lerps between consecutive ones)
        for (int k = 1; k < 4; k++) e.color_t[k] = std::max(e.color_t[k], e.color_t[k - 1]);
        std::memcpy(e.colors, ps.colors, sizeof e.colors);
    }
    // ---- size over life ----
    if (!ps.scales.empty()) {
        const size_t n = ps.scales.size();
        if (n <= OSK_PSYS_MAX_SCALES) {
            for (size_t i = 0; i < n; i++) e.scale[i] = ps.scales[i];
            e.scale_count = (u32)n;
        } else {
            for (u32 i = 0; i < OSK_PSYS_MAX_SCALES; i++) {  // resample at uniform t
                f32 t = (f32)i / (OSK_PSYS_MAX_SCALES - 1) * (f32)(n - 1);
                size_t a = (size_t)t, b = std::min(a + 1, n - 1);
                f32 f = t - (f32)a;
                e.scale[i] = ps.scales[a] + (ps.scales[b] - ps.scales[a]) * f;
            }
            e.scale_count = OSK_PSYS_MAX_SCALES;
        }
    }
    // ---- rotation ----
    if (ps.rotation) {
        e.flags |= OSK_PSYS_F_ROTATION;
        if (ps.rot_random_sign) e.flags |= OSK_PSYS_F_ROT_RANDOM_SIGN;
        e.rot_angle = ps.rot_angle;
        e.rot_angle_var = ps.rot_angle_var;
        e.rot_speed = ps.rot_speed;
        e.rot_speed_var = ps.rot_speed_var;
    }
    // ---- forces ----
    bool any_world = false, any_local = false;
    for (const auto &g : ps.gravity) {
        if (getenv("OSK_PSYS_GRAV_DEBUG"))
            out.notes.push_back("gravity force " + std::to_string(g.force) + " decay " + std::to_string(g.decay) + " strength " +
                                std::to_string(g.strength) + " axis " + std::to_string(g.axis[0]) + "," + std::to_string(g.axis[1]) +
                                "," + std::to_string(g.axis[2]) + " world " + std::to_string(g.world_aligned) + " turb " +
                                std::to_string(g.turbulence) + " x" + std::to_string(g.turbulence_scale) + " active " +
                                std::to_string(g.active));
        if (!g.active) continue;
        if (g.force == 1) {  // spherical: towards the gravity object
            e.flags |= OSK_PSYS_F_SPHERICAL_GRAVITY;
            m34_point(place, g.pos, e.gravity_center);
            e.gravity_sph += g.strength * sys_scale;
        } else {
            f32 a[3];
            if (g.world_aligned) std::memcpy(a, g.axis, sizeof a);
            else m34_dir(place, g.axis, a);
            f32 l = len3(a);
            if (l > 1e-6f)
                for (int k = 0; k < 3; k++) e.gravity[k] += a[k] / l * g.strength * sys_scale;
        }
        (g.world_aligned ? any_world : any_local) = true;
        e.turbulence += g.turbulence * std::fabs(g.strength) * sys_scale;  // [INF] fraction of the strength
    }
    if (any_world && !any_local) e.flags |= OSK_PSYS_F_GRAVITY_WORLD;
    if (any_world && any_local) out.notes.push_back("mixed world-aligned and local gravity: treated as local");
    if (ps.drag) e.drag = ps.drag_pct;
    // ---- sub-textures ----
    if (!ps.subtex.empty()) {
        for (const auto &r : ps.subtex) out.uvs.push_back({unorm16(r[0]), unorm16(r[1]), unorm16(r[2]), unorm16(r[3])});
        e.uv_count = (u16)std::min<size_t>(out.uvs.size(), 0xFFFF);
        if (ps.subtex_mod) {
            e.flags |= OSK_PSYS_F_SUBTEX;
            e.subtex[0] = ps.subtex_params[0];
            e.subtex[1] = ps.subtex_params[1];
            e.subtex[2] = ps.subtex_params[2];
            e.subtex[3] = ps.subtex_params[5];
            st.subtex++;
        }
    }
    if (ps.lod) {
        e.flags |= OSK_PSYS_F_LOD;
        for (int k = 0; k < 4; k++) e.lod[k] = ps.lod_params[k];
    }
    if (ps.world_space) e.flags |= OSK_PSYS_F_WORLD_SPACE;
    if (ps.block_type == "BSStripParticleSystem") e.flags |= OSK_PSYS_F_STRIP;
    if (addon) {
        e.flags |= OSK_PSYS_F_ADDON;
        st.addon++;
    }
    // ---- capacity ----
    const f32 life_max = e.life + 0.5f * std::fabs(e.life_var);
    const f32 est = rate * life_max * 1.25f + 1.f;
    e.max_particles = ps.max_particles ? ps.max_particles : (u16)std::min(4096.f, est);
    if (!ps.max_particles) out.notes.push_back("no NiPSysData: capacity from birth rate x life");
    // ---- bounds (conservative): emitter volume + travel + particle size ----
    {
        f32 smax = 1.f;
        for (u32 i = 0; i < e.scale_count; i++) smax = std::max(smax, e.scale[i]);
        const f32 size = (e.radius + std::fabs(e.radius_var)) * smax;
        const f32 vmax = std::fabs(e.speed) + 0.5f * std::fabs(e.speed_var);
        const f32 g = len3(e.gravity) + std::fabs(e.gravity_sph) + e.turbulence;
        // displacement under a constant acceleration a with the runtime drag v *= (1 - drag)^(30 dt) (osk/particles.h):
        // x(T) = v0 (1 - e^-kT) / k + a (T - (1 - e^-kT) / k) / k, k = -30 ln(1 - drag); k = 0: v0 T + a T^2 / 2
        const f32 kd = e.drag > 0.f ? -30.f * std::log(std::max(0.01f, 1.f - std::min(e.drag, 0.99f))) : 0.f;
        auto disp = [&](f32 v0, f32 a, f32 T) {
            if (kd < 1e-4f) return v0 * T + 0.5f * a * T * T;
            const f32 f = (1.f - std::exp(-kd * T)) / kd;
            return v0 * f + a * (T - f) / kd;
        };
        const f32 travel = disp(vmax, g, life_max);
        f32 ext = 0;
        if (e.shape == OSK_PSYS_SHAPE_BOX) ext = 0.5f * len3(e.dims);
        else if (e.shape == OSK_PSYS_SHAPE_SPHERE) ext = e.dims[0];
        else if (e.shape == OSK_PSYS_SHAPE_CYLINDER) ext = std::sqrt(e.dims[0] * e.dims[0] + 0.25f * e.dims[1] * e.dims[1]);
        ext *= m34_scale(e.xform);
        f32 c[3] = {e.xform[3], e.xform[7], e.xform[11]};
        if (e.shape == OSK_PSYS_SHAPE_MESH && !out.points.empty()) {
            f32 mn[3] = {1e30f, 1e30f, 1e30f}, mx[3] = {-1e30f, -1e30f, -1e30f};
            for (size_t i = 0; i + 3 < out.points.size(); i += 4)
                for (int k = 0; k < 3; k++) { mn[k] = std::min(mn[k], out.points[i + k]); mx[k] = std::max(mx[k], out.points[i + k]); }
            for (int k = 0; k < 3; k++) c[k] = 0.5f * (mn[k] + mx[k]);
            f32 d[3] = {mx[0] - mn[0], mx[1] - mn[1], mx[2] - mn[2]};
            ext = 0.5f * len3(d);
        }
        // mean drift along the emission axis + gravity, half of it moves the centre
        f32 axis[3] = {0, 0, 1}, ax[3];
        m34_dir(e.xform, axis, ax);
        f32 al = len3(ax);
        f32 drift[3];
        for (int k = 0; k < 3; k++)
            drift[k] = disp((al > 1e-6f ? ax[k] / al : axis[k]) * e.speed * std::cos(std::min(3.14159f, std::fabs(e.decl))),
                            e.gravity[k], e.life);
        for (int k = 0; k < 3; k++) e.sphere[k] = c[k] + 0.5f * drift[k];
        e.sphere[3] = ext + 0.5f * len3(drift) + travel + size;
    }
    if (!finite_all(e.xform, 12) || !finite_all(e.sphere, 4) || !finite_all(e.gravity, 3))
        return skip("non-finite emitter values");
    for (auto &m : ps.modifiers) st.modifiers[m]++;
    for (auto &u : ps.unhandled) {
        st.unhandled[u]++;
        out.notes.push_back("not converted: " + u);
    }
    for (auto &w : ps.warnings) out.notes.push_back("warning: " + w);
    if (ps.animated) out.notes.push_back("animated ancestor: emitter drawn at its rest transform");
    st.converted++;
    return true;
}

bool psys_same(const PsysEmitterOut &a, const PsysEmitterOut &b) {
    return !std::memcmp(&a.e, &b.e, sizeof a.e) && !std::memcmp(&a.mat, &b.mat, sizeof a.mat) && a.points == b.points && a.uvs == b.uvs &&
           a.textures == b.textures;
}

std::string psys_describe(const OskPsysEmitter &e, const OskMaterial &m) {
    static const char *shapes[] = {"point", "box", "sphere", "cyl", "mesh"};
    char b[1024];
    std::snprintf(b, sizeof b,
                  "%s dims %.1f %.1f %.1f at %.1f %.1f %.1f | rate %.1f%s life %.2f+-%.2f speed %.1f+-%.1f decl %.2f+-%.2f "
                  "| r %.1f+-%.1f scales %u [%.2f..%.2f] | max %u | grav %.1f %.1f %.1f sph %.1f turb %.1f drag %.2f | "
                  "rot %s %.2f/%.2f | col %s fade %.2f/%.2f c0 %.2f %.2f %.2f %.2f c1 %.2f %.2f %.2f %.2f c2 %.2f %.2f %.2f %.2f | "
                  "uv %u%s | blend %u/%u flags %08X emit %.2f %.2f %.2f x%.2f | sphere r %.0f",
                  shapes[e.shape < 5 ? e.shape : 0], e.dims[0], e.dims[1], e.dims[2], e.xform[3], e.xform[7], e.xform[11],
                  e.birth_rate, e.birth_key_count ? " (keyed)" : "", e.life, e.life_var, e.speed, e.speed_var, e.decl,
                  e.decl_var, e.radius, e.radius_var, e.scale_count, e.scale_count ? e.scale[0] : 1.f,
                  e.scale_count ? e.scale[e.scale_count - 1] : 1.f, e.max_particles, e.gravity[0], e.gravity[1],
                  e.gravity[2], e.gravity_sph, e.turbulence, e.drag, (e.flags & OSK_PSYS_F_ROTATION) ? "on" : "off",
                  e.rot_speed, e.rot_speed_var, (e.flags & OSK_PSYS_F_SIMPLE_COLOR) ? "simple" : "init", e.fade_in,
                  e.fade_out, e.colors[0][0], e.colors[0][1], e.colors[0][2], e.colors[0][3], e.colors[1][0], e.colors[1][1],
                  e.colors[1][2], e.colors[1][3], e.colors[2][0], e.colors[2][1], e.colors[2][2], e.colors[2][3],
                  e.uv_count, (e.flags & OSK_PSYS_F_SUBTEX) ? " flipbook" : "", m.blend_src, m.blend_dst, m.flags,
                  m.emissive[0], m.emissive[1], m.emissive[2], m.emissive[3], e.sphere[3]);
    return b;
}

std::string validate_osps(const u8 *p, size_t n) {
    if (n < sizeof(OskPsysHeader)) return "short payload";
    OskPsysHeader h;
    std::memcpy(&h, p, sizeof h);
    if (h.magic != OSK_PSYS_MAGIC || h.version != OSK_PSYS_VERSION) return "bad magic / version";
    auto sec = [&](u32 off, u32 count, size_t sz) { return (off & 15u) == 0 && (u64)off + (u64)count * sz <= n; };
    if (!sec(h.set_offset, h.set_count, sizeof(OskPsysSet)) || !sec(h.base_offset, h.base_count, sizeof(OskPsysBase)) ||
        !sec(h.emitter_offset, h.emitter_count, sizeof(OskPsysEmitter)) ||
        !sec(h.material_offset, h.material_count, sizeof(OskMaterial)) || !sec(h.point_offset, h.point_count, 16) ||
        !sec(h.uv_offset, h.uv_count, 8))
        return "section out of range / misaligned";
    const OskPsysSet *sets = (const OskPsysSet *)(p + h.set_offset);
    for (u32 i = 0; i < h.set_count; i++) {
        if (i && sets[i].mesh_key <= sets[i - 1].mesh_key) return "sets not sorted";
        if ((u64)sets[i].emitter_first + sets[i].emitter_count > h.emitter_count || !sets[i].emitter_count)
            return "set emitter range";
    }
    const OskPsysBase *bases = (const OskPsysBase *)(p + h.base_offset);
    for (u32 i = 0; i < h.base_count; i++) {
        if (i && bases[i].form_id <= bases[i - 1].form_id) return "bases not sorted";
        if (bases[i].set_index >= h.set_count) return "base set index";
    }
    const OskPsysEmitter *em = (const OskPsysEmitter *)(p + h.emitter_offset);
    for (u32 i = 0; i < h.emitter_count; i++) {
        if (em[i].material >= h.material_count) return "emitter material index";
        if ((u64)em[i].point_first + em[i].point_count > h.point_count) return "emitter point range";
        if ((u64)em[i].uv_first + em[i].uv_count > h.uv_count) return "emitter uv range";
        if (em[i].shape > OSK_PSYS_SHAPE_MESH || em[i].birth_key_count > OSK_PSYS_MAX_BIRTH_KEYS ||
            em[i].vis_key_count > 4 || em[i].scale_count > OSK_PSYS_MAX_SCALES)
            return "emitter field range";
        if (!(em[i].life > 0.f) || !(em[i].birth_rate > 0.f)) return "emitter life / rate";
    }
    return "";
}

}  // namespace oska
