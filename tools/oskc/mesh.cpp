#include "mesh.h"
#include "nif_chain.h"
#include "prop_graph.h"
#include "subspec.h"
#include "sun_bake.h"

#include "util.h"

#include <strings.h>
#include <unordered_map>
#include <vector>
#include <osk/hash.h>
#include <osk/skin.h>
#include <osk/mesh_cells.h>
#include <cstdio>

#include <meshoptimizer.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>

namespace oska {

std::set<std::string> *g_mesh_textures;

namespace {

struct V {
    f32 p[3];
    f32 n[3];
    f32 uv[2];
    f32 c[4];
    f32 t[4];  // tangent xyz, w = bitangent sign
    u32 part;  // NifGeom::part + 1, 0 = none
};

// Which NIF array holds dP/du? Determined empirically on Skyrim LE data (see mesh report:
// tangent_validation). Bethesda's exporter stores dP/du in the array nif.xml calls "Bitangents".
constexpr bool kNifBitangentsAreDPDU = true;

f32 dot3(const f32 *a, const f32 *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
void cross3(const f32 *a, const f32 *b, f32 *o) {
    o[0] = a[1] * b[2] - a[2] * b[1];
    o[1] = a[2] * b[0] - a[0] * b[2];
    o[2] = a[0] * b[1] - a[1] * b[0];
}
bool norm3(f32 *v) {
    f32 l = std::sqrt(dot3(v, v));
    if (l < 1e-12f) return false;
    v[0] /= l; v[1] /= l; v[2] /= l;
    return true;
}
void any_perp(const f32 *n, f32 *t) {
    f32 a[3] = {std::fabs(n[0]) < 0.9f ? 1.f : 0.f, std::fabs(n[0]) < 0.9f ? 0.f : 1.f, 0};
    f32 c[3];
    cross3(n, a, c);
    norm3(c);
    t[0] = c[0]; t[1] = c[1]; t[2] = c[2];
}

s8 snorm8(f32 v) {
    f32 r = std::round(v * 127.f);
    return (s8)std::max(-127.f, std::min(127.f, r));
}
u8 unorm8(f32 v) { return (u8)std::max(0.f, std::min(255.f, std::round(v * 255.f))); }

// per-vertex dP/du, dP/dv accumulation (Lengyel)
void compute_uv_frames(const NifGeom &g, std::vector<f32> &T, std::vector<f32> &B) {
    size_t nv = g.pos.size() / 3;
    T.assign(nv * 3, 0.f);
    B.assign(nv * 3, 0.f);
    if (g.uv.empty()) return;
    for (size_t i = 0; i + 2 < g.tris.size(); i += 3) {
        u32 a = g.tris[i], b = g.tris[i + 1], c = g.tris[i + 2];
        const f32 *p0 = &g.pos[a * 3], *p1 = &g.pos[b * 3], *p2 = &g.pos[c * 3];
        const f32 *w0 = &g.uv[a * 2], *w1 = &g.uv[b * 2], *w2 = &g.uv[c * 2];
        f32 e1[3] = {p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2]};
        f32 e2[3] = {p2[0] - p0[0], p2[1] - p0[1], p2[2] - p0[2]};
        f32 s1 = w1[0] - w0[0], t1 = w1[1] - w0[1], s2 = w2[0] - w0[0], t2 = w2[1] - w0[1];
        f32 det = s1 * t2 - s2 * t1;
        if (std::fabs(det) < 1e-20f) continue;
        f32 r = 1.f / det;
        f32 sd[3], td[3];
        for (int k = 0; k < 3; k++) {
            sd[k] = (t2 * e1[k] - t1 * e2[k]) * r;
            td[k] = (s1 * e2[k] - s2 * e1[k]) * r;
        }
        for (u32 v : {a, b, c})
            for (int k = 0; k < 3; k++) { T[v * 3 + k] += sd[k]; B[v * 3 + k] += td[k]; }
    }
}

struct Batch {
    u16 material;
    u16 subflags;  // OSK_SUBMESH_*
    std::vector<V> verts;
    std::vector<u32> idx;
    s32 bb = -1;   // [v1.10] billboard node (index into the mesh's billboard list), -1 = none
    bool scb = false;  // a weapon's scabbard (its "Scb" node subtree): kept apart from the blade (MeshResult::sub_scabbard)
};

void sphere_of(const V *v, size_t n, const f32 *mn_in, const f32 *mx_in, f32 *out) {
    f32 c[3] = {(mn_in[0] + mx_in[0]) * .5f, (mn_in[1] + mx_in[1]) * .5f, (mn_in[2] + mx_in[2]) * .5f};
    f32 r2 = 0;
    for (size_t i = 0; i < n; i++) {
        f32 d[3] = {v[i].p[0] - c[0], v[i].p[1] - c[1], v[i].p[2] - c[2]};
        r2 = std::max(r2, dot3(d, d));
    }
    out[0] = c[0]; out[1] = c[1]; out[2] = c[2];
    out[3] = std::sqrt(r2);
}

// 3x4 row-major affine helpers (column vectors)
void m34_mul(const f32 *a, const f32 *b, f32 *r) {
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) r[i * 4 + j] = a[i * 4] * b[j] + a[i * 4 + 1] * b[4 + j] + a[i * 4 + 2] * b[8 + j];
        r[i * 4 + 3] = a[i * 4] * b[3] + a[i * 4 + 1] * b[7] + a[i * 4 + 2] * b[11] + a[i * 4 + 3];
    }
}
bool m34_inverse(const f32 *m, f32 *r) {
    f32 a = m[0], b = m[1], c = m[2], d = m[4], e = m[5], f = m[6], g = m[8], h = m[9], i = m[10];
    f32 A = e * i - f * h, B = -(d * i - f * g), C = d * h - e * g;
    f32 det = a * A + b * B + c * C;
    if (std::fabs(det) < 1e-20f) return false;
    f32 id = 1.f / det;
    f32 R[9] = {A * id, -(b * i - c * h) * id, (b * f - c * e) * id,
                B * id, (a * i - c * g) * id, -(a * f - c * d) * id,
                C * id, -(a * h - b * g) * id, (a * e - b * d) * id};
    for (int k = 0; k < 3; k++) {
        r[k * 4 + 0] = R[k * 3 + 0]; r[k * 4 + 1] = R[k * 3 + 1]; r[k * 4 + 2] = R[k * 3 + 2];
        r[k * 4 + 3] = -(R[k * 3 + 0] * m[3] + R[k * 3 + 1] * m[7] + R[k * 3 + 2] * m[11]);
    }
    return true;
}

// Skinned shape in a static mesh (tree wind bones, cloth banners, cobwebs, posed dead animals): assembles triangles
// from the skin partitions when the shape data has none, and measures the NIF's own node pose,
// p' = sum_b w_b * BoneWorld_b * SkinToBone_b * inverse(ShapeWorld) * p (same chain as skin.cpp, where it reproduces
// the bind pose of actor meshes to 0.0000 units). With apply_pose the posed positions replace the bind (shape-space)
// positions; by default the bind pose is kept because the node pose of trees is far from bind (up to 1273 units for pines)
// and has not been verified against the game (banners: see convert_nif). Returns the max |posed - bind|.
f32 bake_skinned_static(NifGeom &g, bool apply_pose) {
    const NifSkin &sk = g.skin;
    size_t nv = g.pos.size() / 3;
    if (g.tris.empty()) {
        for (const NifSkinPartition &p : sk.parts)
            for (u32 t : p.tris) g.tris.push_back(t < p.vmap.size() ? p.vmap[t] : 0);
        // drop degenerates introduced by remapping
        std::vector<u32> keep;
        for (size_t i = 0; i + 2 < g.tris.size(); i += 3) {
            u32 a = g.tris[i], b = g.tris[i + 1], c = g.tris[i + 2];
            if (a == b || b == c || a == c || a >= nv || b >= nv || c >= nv) continue;
            keep.insert(keep.end(), {a, b, c});
        }
        g.tris.swap(keep);
    }
    // per-vertex influences (nif bone, weight)
    std::vector<std::vector<std::pair<u16, f32>>> inf(nv);
    if (!sk.vertex_weights.empty()) {
        for (size_t i = 0; i < nv && i < sk.vertex_weights.size(); i++) inf[i] = sk.vertex_weights[i];
    } else {
        for (const NifSkinPartition &p : sk.parts) {
            u32 wpv = p.weights_per_vertex;
            if (!wpv || p.weights.size() < p.vmap.size() * wpv || p.bone_idx.size() < p.vmap.size() * wpv) continue;
            for (size_t v = 0; v < p.vmap.size(); v++) {
                u32 gv = p.vmap[v];
                if (gv >= nv || !inf[gv].empty()) continue;
                for (u32 k = 0; k < wpv; k++) {
                    f32 w = p.weights[v * wpv + k];
                    u8 bi = p.bone_idx[v * wpv + k];
                    if (w > 0.f && bi < p.bones.size()) inf[gv].push_back({p.bones[bi], w});
                }
            }
        }
    }
    f32 winv[12];
    if (!m34_inverse(sk.shape_world, winv)) return 0.f;
    std::vector<std::array<f32, 12>> skin_m(sk.bone_names.size());
    std::vector<u8> ok(sk.bone_names.size(), 0);
    for (size_t b = 0; b < sk.bone_names.size(); b++) {
        if (b >= sk.bone_world_valid.size() || !sk.bone_world_valid[b] || b >= sk.skin_to_bone.size()) continue;
        f32 t[12];
        m34_mul(sk.bone_world[b].data(), sk.skin_to_bone[b].data(), t);
        m34_mul(t, winv, skin_m[b].data());
        ok[b] = 1;
    }
    f32 max_d = 0.f;
    for (size_t i = 0; i < nv; i++) {
        f32 acc[3] = {0, 0, 0}, wsum = 0;
        bool good = !inf[i].empty();
        for (auto &bw : inf[i]) {
            if (bw.first >= ok.size() || !ok[bw.first]) { good = false; break; }
            const f32 *m = skin_m[bw.first].data();
            const f32 *p = &g.pos[i * 3];
            for (int k = 0; k < 3; k++) acc[k] += bw.second * (m[k * 4] * p[0] + m[k * 4 + 1] * p[1] + m[k * 4 + 2] * p[2] + m[k * 4 + 3]);
            wsum += bw.second;
        }
        if (!good || wsum <= 0.f) continue;
        f32 np[3];
        for (int k = 0; k < 3; k++) np[k] = acc[k] / wsum;
        if (!apply_pose) {
            for (int k = 0; k < 3; k++) max_d = std::max(max_d, std::fabs(np[k] - g.pos[i * 3 + k]));
            continue;
        }
        // rotate normals / tangents with the dominant bone (approximation; identity at bind pose)
        u16 dom = inf[i][0].first;
        f32 dw = inf[i][0].second;
        for (auto &bw : inf[i]) if (bw.second > dw) { dw = bw.second; dom = bw.first; }
        const f32 *m = skin_m[dom].data();
        auto rot = [&](std::vector<f32> &v) {
            if (v.size() < (i + 1) * 3) return;
            f32 *d = &v[i * 3], o[3];
            for (int k = 0; k < 3; k++) o[k] = m[k * 4] * d[0] + m[k * 4 + 1] * d[1] + m[k * 4 + 2] * d[2];
            f32 l = std::sqrt(o[0] * o[0] + o[1] * o[1] + o[2] * o[2]);
            if (l > 1e-12f) for (int k = 0; k < 3; k++) d[k] = o[k] / l;
        };
        rot(g.nrm);
        rot(g.tan);
        rot(g.bitan);
        for (int k = 0; k < 3; k++) {
            max_d = std::max(max_d, std::fabs(np[k] - g.pos[i * 3 + k]));
            g.pos[i * 3 + k] = np[k];
        }
    }
    return max_d;
}

}  // namespace

ShapeClass classify_shape(const NifGeom &g, bool lod) {
    if (g.editor_marker) return ShapeClass::SkipEditorMarker;
    if (g.emitter_mesh) return ShapeClass::SkipEmitterMesh;
    if (!lod && g.mat.shader_block.empty()) return ShapeClass::SkipNoShader;
    return ShapeClass::Render;
}

const char *shape_class_name(ShapeClass c) {
    switch (c) {
    case ShapeClass::Render: return "render";
    case ShapeClass::SkipEditorMarker: return "skip (editor marker)";
    case ShapeClass::SkipEmitterMesh: return "skip (particle emitter mesh)";
    case ShapeClass::SkipNoShader: return "skip (no shader property)";
    }
    return "?";
}

bool is_lod_mesh_path(const std::string &p) {
    return ends_with(p, ".btr") || ends_with(p, ".bto") || starts_with(p, "meshes/terrain/") ||
           starts_with(p, "meshes/lod/");
}

OskMaterial build_material(const NifMaterial &m, bool has_colors, bool lod, const MeshOptions &o,
                           std::vector<std::string> &tex, MeshStats &st) {
    OskMaterial r{};
    r.uv_scale[0] = r.uv_scale[1] = 1.f;
    r.alpha = 1.f;
    r.env_scale = 1.f;
    r.specular[0] = r.specular[1] = r.specular[2] = 0.f;
    r.specular[3] = 0.f;
    auto key = [&](const std::string &raw) -> u64 {
        std::string p = norm_texture_path(raw);
        if (p.empty()) return 0;
        tex.push_back(p);
        return osk_path_key(p.c_str());
    };
    u32 f1 = m.flags1, f2 = m.flags2;
    u32 flags = 0;
    u8 cls = OSK_SHADER_LIT;
    if (m.kind == NifMaterial::LIGHTING || m.kind == NifMaterial::EFFECT) {
        r.clamp_mode = (u8)(((m.clamp_mode & 2) ? 0 : OSK_CLAMP_S) | ((m.clamp_mode & 1) ? 0 : OSK_CLAMP_T));
        r.uv_offset[0] = m.uv_offset[0]; r.uv_offset[1] = m.uv_offset[1];
        r.uv_scale[0] = m.uv_scale[0]; r.uv_scale[1] = m.uv_scale[1];
        if (f2 & SLSF2_DOUBLE_SIDED) flags |= OSK_MAT_TWO_SIDED;
        if ((f2 & SLSF2_VERTEX_COLORS) && has_colors) flags |= OSK_MAT_VERTEX_COLOR;
        if ((f1 & SLSF1_VERTEX_ALPHA) && has_colors) flags |= OSK_MAT_VERTEX_ALPHA;
        if (f1 & (SLSF1_DECAL | SLSF1_DYNAMIC_DECAL)) flags |= OSK_MAT_DECAL;
        if (!(f2 & SLSF2_ZBUFFER_WRITE)) flags |= OSK_MAT_NO_ZWRITE;
        if (m.has_controller) flags |= OSK_MAT_SHADER_ANIM;
    }
    if (m.kind == NifMaterial::LIGHTING) {
        r.diffuse_key = key(m.textures[0]);
        bool nm = !m.textures[1].empty() && !norm_texture_path(m.textures[1]).empty();
        if (nm && lod && o.lod_drop_normal_maps) {
            st.lod_normal_maps_dropped++;
            nm = false;
        }
        // Refraction-only: SLSF1 Refraction (bit 15; heat waves, "Refract" shapes) or diffuse == normal map.
        // Fire_Refraction (bit 16) alone appears on real surfaces (wisp crystal, Nocturnal goo) and is ignored.
        bool refraction = (f1 & SLSF1_REFRACTION) != 0 ||
                          (r.diffuse_key && nm && norm_texture_path(m.textures[0]) == norm_texture_path(m.textures[1]));
        if (nm) {
            r.normal_key = key(m.textures[1]);
            flags |= OSK_MAT_NORMAL_MAP;
            // Distant terrain (.btr) normal maps are model-space (build_mesh drops the tangent-space ones of the objects).
            if ((f1 & SLSF1_MODEL_SPACE_NORMALS) || lod) {
                flags |= OSK_MAT_MODEL_SPACE_NORMALS;
                st.model_space_normals++;
            }
            if (lod) st.lod_normal_maps_kept++;
        }
        if (refraction) {
            flags |= OSK_MAT_REFRACTION;
            st.refraction_materials++;
        }
        if (f2 & SLSF2_SOFT_LIGHTING) flags |= OSK_MAT_SOFT_LIGHT;
        if (f2 & SLSF2_RIM_LIGHTING) flags |= OSK_MAT_RIM_LIGHT;
        r.param_h[0] = f32_to_f16(m.lighting_effect[0]);
        r.param_h[1] = f32_to_f16(m.lighting_effect[1]);
        if ((f2 & SLSF2_GLOW_MAP) || m.shader_type == 2) {
            if (!m.textures[2].empty()) r.glow_key = key(m.textures[2]);
            flags |= OSK_MAT_GLOW;
        }
        // Own_Emit is set by default on most Skyrim materials; only meaningful with a non-black emissive.
        if ((f1 & SLSF1_OWN_EMIT) && m.emissive_mult > 0.f &&
            (m.emissive[0] > 0.f || m.emissive[1] > 0.f || m.emissive[2] > 0.f))
            flags |= OSK_MAT_GLOW;
        if ((f1 & SLSF1_ENVMAP) || m.shader_type == 1) {
            if (!m.textures[4].empty()) {
                r.env_key = key(m.textures[4]);
                if (!m.textures[5].empty()) r.env_mask_key = key(m.textures[5]);
                flags |= OSK_MAT_ENV_MAP;
            }
        }
        if (f1 & SLSF1_SPECULAR) {
            flags |= OSK_MAT_SPECULAR;
            for (int k = 0; k < 3; k++) r.specular[k] = m.specular[k] * m.specular_strength;
        }
        r.specular[3] = m.glossiness;
        if ((f2 & SLSF2_TREE_ANIM) || m.shader_type == 12) flags |= OSK_MAT_TREE_ANIM;
        if (m.shader_type == 5 || m.shader_type == 4) flags |= OSK_MAT_HAS_SKIN_TINT;
        for (int k = 0; k < 3; k++) r.emissive[k] = m.emissive[k];
        r.emissive[3] = m.emissive_mult;
        r.alpha = m.alpha;
        r.env_scale = (refraction && !(flags & OSK_MAT_ENV_MAP)) ? m.refraction_strength : m.env_scale;
        if (m.shader_type == 5) cls = OSK_SHADER_SKIN;
        else if (m.shader_type == 6) cls = OSK_SHADER_HAIR;
        else if (flags & OSK_MAT_NORMAL_MAP) cls = OSK_SHADER_LIT_NM;
        // [v1.6] SKIN / HAIR tint colour bytes (mesh.h "[v1.6] actor shading")
        if ((m.shader_type == 5 || m.shader_type == 6) && m.has_tint) {
            u8 *t[3] = {&r.effect_lighting, &r.sky_object, &r.sky_layer};
            for (int k = 0; k < 3; k++) {
                f32 v = m.tint_color[k] * 128.f + 0.5f;  // range 0 .. 1.99 (mesh.h [v1.6])
                *t[k] = (u8)(v < 0.f ? 0.f : v > 255.f ? 255.f : v);
            }
            if (!(r.effect_lighting | r.sky_object | r.sky_layer)) r.sky_layer = 1;  // black tint != "no tint"
        }
        // [v1.6] FaceGen head with its tint texture (slot 6): facetint in glow_key, detail map (slot 3) in env_key.
        if (m.shader_type == 4 && !norm_texture_path(m.textures[6]).empty()) {
            cls = OSK_SHADER_FACEGEN;
            r.glow_key = key(m.textures[6]);
            r.env_key = norm_texture_path(m.textures[3]).empty() ? 0 : key(m.textures[3]);
            st.facegen_materials++;
        }
        // [v1.8] skin subsurface (slot 2, soft/rim lighting) + model-space specular map (slot 7) as one derived texture
        // "<sk>|<s>" in env_mask_key (mesh.h "[v1.8] skin subsurface / specular"; osk-tex builds it).
        if ((m.shader_type == 4 || m.shader_type == 5) && o.skin_subsurface) {
            std::string sk = (f2 & (SLSF2_SOFT_LIGHTING | SLSF2_RIM_LIGHTING)) ? norm_texture_path(m.textures[2]) : "";
            std::string s = ((f1 & SLSF1_MODEL_SPACE_NORMALS) && (f1 & SLSF1_SPECULAR)) ? norm_texture_path(m.textures[7])
                                                                                        : "";
            // Vanilla body / hand NIFs leave slot 7 empty: the game supplies the _S map through the race skin
            // texture set (TXST, e.g. FemaleHands_1_sk.dds + FemaleHands_1_S.dds).  Use the _sk sibling then;
            // osk-tex treats a missing _s part as "no specular" (alpha 0).
            if (s.empty() && (f1 & SLSF1_MODEL_SPACE_NORMALS) && (f1 & SLSF1_SPECULAR)) s = subspec_sibling_s(sk);
            if (!sk.empty() || !s.empty()) {
                std::string v = subspec_path(sk, s);
                tex.push_back(v);
                r.env_mask_key = osk_path_key(v.c_str());
                flags |= OSK_MAT_SUBSURFACE;
                st.subsurface_materials++;
            }
        }
        // [v1.8] eye environment map (type 16, SLSF1 Eye_Environment_Mapping): cube in env_key, mask in env_mask_key.
        if (m.shader_type == 16 && (f1 & SLSF1_EYE_ENVMAP) && !norm_texture_path(m.textures[4]).empty() &&
            o.skin_subsurface) {
            cls = OSK_SHADER_EYE;
            r.env_key = key(m.textures[4]);
            r.env_mask_key = key(m.textures[5]);
            r.env_scale = m.env_scale;
            flags |= OSK_MAT_ENV_MAP;
            st.eye_materials++;
        }
        // [v1.11] multi-layer parallax (type 11): inner layer (slot 6) in glow_key, parameters in the free bytes
        // (mesh.h OSK_MAT_LAYER_PARALLAX). Always specular: the renderer derives the view vector from the half vector.
        if (m.shader_type == 11 && (f2 & SLSF2_MULTI_LAYER_PARALLAX) && o.layer_parallax && cls == OSK_SHADER_LIT_NM &&
            !(flags & OSK_MAT_MODEL_SPACE_NORMALS) && !norm_texture_path(m.textures[6]).empty()) {
            r.glow_key = key(m.textures[6]);
            flags |= OSK_MAT_LAYER_PARALLAX;
            if (!(flags & OSK_MAT_SPECULAR)) {
                flags |= OSK_MAT_SPECULAR;
                r.specular[0] = r.specular[1] = r.specular[2] = 0.f;
            }
            if (!(r.specular[3] > 0.f)) r.specular[3] = 1.f;
            r.env_scale = m.parallax[0];
            auto u8c = [](f32 v) { return (u8)std::lround(std::max(0.f, std::min(255.f, v))); };
            auto s8c = [](f32 v) { return (u8)(s8)std::lround(std::max(-127.f, std::min(127.f, v))); };
            r.sky_object = u8c(m.parallax[1] * 255.f);
            r.effect_lighting = s8c(m.parallax[2] * 16.f);
            r.sky_layer = s8c(m.parallax[3] * 16.f);
            st.layer_parallax_materials++;
        }
        bool lod_shader = m.shader_type == 9 || m.shader_type == 13 || m.shader_type == 15 || m.shader_type == 18 ||
                          m.shader_type == 19 || (f2 & (SLSF2_LOD_LANDSCAPE | SLSF2_LOD_OBJECTS | SLSF2_HD_LOD_OBJECTS));
        if (lod || lod_shader) cls = OSK_SHADER_LOD;
    } else if (m.kind == NifMaterial::EFFECT) {
        flags |= OSK_MAT_EFFECT;
        r.diffuse_key = key(m.effect_source);
        if ((f2 & SLSF2_WEAPON_BLOOD) && r.diffuse_key) {  // issue #4: its masks made colour (subspec.h)
            tex.back() += weapon_blood_suffix();
            r.diffuse_key = osk_path_key(tex.back().c_str());
        }
        for (int k = 0; k < 3; k++) r.emissive[k] = m.effect_emissive[k];
        r.emissive[3] = m.emissive_mult;
        r.alpha = m.effect_emissive[3];
        cls = OSK_SHADER_EFFECT;
        if (f1 & SLSF1_USE_FALLOFF) {
            flags |= OSK_MAT_EFFECT_FALLOFF;
            for (int k = 0; k < 4; k++) r.specular[k] = m.effect_falloff[k];
        }
        if ((f1 & SLSF1_SOFT_EFFECT) && m.effect_soft_depth > 0.f) {
            flags |= OSK_MAT_SOFT_EFFECT;
            r.param_h[0] = f32_to_f16(m.effect_soft_depth);
        }
        if (f2 & SLSF2_EFFECT_LIGHTING) flags |= OSK_MAT_EFFECT_LIT;
        r.effect_lighting = m.effect_lighting_influence;
        if (f1 & (SLSF1_GREYSCALE_TO_PALETTE_COLOR | SLSF1_GREYSCALE_TO_PALETTE_ALPHA)) {
            u64 pk = key(m.effect_greyscale);
            if (pk) {
                r.env_mask_key = pk;
                if (f1 & SLSF1_GREYSCALE_TO_PALETTE_COLOR) flags |= OSK_MAT_PALETTE_COLOR;
                if (f1 & SLSF1_GREYSCALE_TO_PALETTE_ALPHA) flags |= OSK_MAT_PALETTE_ALPHA;
            }
        }
    } else if (m.kind == NifMaterial::OTHER) {
        if (m.shader_block == "BSSkyShaderProperty") {
            flags |= OSK_MAT_SKY;
            cls = OSK_SHADER_SKY;
            r.diffuse_key = key(m.sky_source);
            r.sky_object = (u8)std::min<u32>(m.sky_object_type, 255);
            r.uv_offset[0] = m.uv_offset[0]; r.uv_offset[1] = m.uv_offset[1];
            r.uv_scale[0] = m.uv_scale[0]; r.uv_scale[1] = m.uv_scale[1];
            if ((f2 & SLSF2_VERTEX_COLORS) && has_colors) flags |= OSK_MAT_VERTEX_COLOR;
            if ((f1 & SLSF1_VERTEX_ALPHA) && has_colors) flags |= OSK_MAT_VERTEX_ALPHA;
            if (m.has_controller) flags |= OSK_MAT_SHADER_ANIM;
            flags |= OSK_MAT_NO_ZWRITE;
        } else if (m.shader_block.find("Sky") != std::string::npos) { flags |= OSK_MAT_SKY; cls = OSK_SHADER_SKY; }
        else if (m.shader_block.find("Water") != std::string::npos) {
            flags |= OSK_MAT_WATER;
            cls = OSK_SHADER_WATER;
            if (!lod) r.normal_key = key("textures/water/defaultwater.dds");
            if (o.variant) r.env_mask_key = o.variant->water;
        }
        if (lod) cls = OSK_SHADER_LOD;
    } else if (lod) {
        // .btr/.bto shapes without a shader are the flat LOD water planes (constant Z = water height)
        flags |= OSK_MAT_WATER;
        cls = OSK_SHADER_WATER;
    }
    if (m.has_alpha_prop) {
        u16 af = m.alpha_flags;
        if (af & 1) {
            flags |= OSK_MAT_ALPHA_BLEND;
            r.blend_src = (u8)((af >> 1) & 0xF);
            r.blend_dst = (u8)((af >> 5) & 0xF);
        }
        if (af & (1u << 9)) {
            flags |= OSK_MAT_ALPHA_TEST;
            r.alpha_ref = m.alpha_threshold;
        }
    }
    if ((flags & OSK_MAT_EFFECT) && (f2 & SLSF2_WEAPON_BLOOD)) {
        // issue #4: Skyrim multiplies the blood in (0x1243: ZERO, SRC_COLOR, test > 0); its texture is baked for an
        // alpha blend instead (subspec.h build_weapon_blood_dds), which the draw's alpha fades as the blood dries
        flags = (flags | OSK_MAT_ALPHA_BLEND) & ~(u32)OSK_MAT_ALPHA_TEST;
        r.blend_src = 6, r.blend_dst = 7;
    }
    if (cls == OSK_SHADER_LIT || cls == OSK_SHADER_LIT_NM) {
        if ((flags & OSK_MAT_ALPHA_TEST) && ((flags & OSK_MAT_TWO_SIDED) || (flags & OSK_MAT_TREE_ANIM)))
            cls = OSK_SHADER_FOLIAGE;
    }
    r.flags = flags;
    r.shader_class = cls;
    return r;
}

void apply_variant(NifFile &nif, const oskv::Variant &v) {
    for (const oskv::TexSwap &sw : v.swaps) {
        bool any = false;
        for (NifGeom &g : nif.geoms)
            if (g.name == sw.shape) any = true;
        u32 gi = 0;
        for (NifGeom &g : nif.geoms) {
            if (any ? g.name != sw.shape : gi++ != sw.index) continue;
            for (int k = 0; k < 8; k++)
                if (k >= 2 || !sw.tex[k].empty()) g.mat.textures[k] = sw.tex[k];
        }
    }
}

f32 bake_skin(NifGeom &g, bool node_pose) { return bake_skinned_static(g, node_pose); }

bool convert_nif(const u8 *data, size_t size, const std::string &path, const MeshOptions &opt, MeshResult &out,
                 std::string &err) {
    NifFile nif;
    NifParseOptions po;
    po.picked = opt.picked;
    po.skinned = opt.bake_skinned;
    if (!opt.pose.empty()) po.node_local = &opt.pose;
    std::map<std::string, bool> shown = opt.shown;
    if (!opt.clips.empty()) {
        po.sequences = &opt.clips;
        NifFile plain;
        if (shown.empty() && nif_parse(data, size, plain, err)) {
            shown = seq::File{std::vector<u8>(data, data + size), plain}.shown_in(opt.clips);
        }
    }
    if (!shown.empty()) po.shown = &shown;
    std::map<std::string, std::array<f32, 12>> settled;
    if (NifFile plain; !opt.clips.empty() && is_ash_pile(path) && nif_parse(data, size, plain, err)) {
        seq::Sequence q;
        std::string why;
        if ((seq::File{std::vector<u8>(data, data + size), plain}).sequence(opt.clips[0].c_str(), q, why))
            for (const auto &n : q.nodes)
                if (const auto it = plain.node_local.find(n.first); it != plain.node_local.end()) {
                    seq::M l = seq::wide(it->second);
                    n.second.at(q.start, l);
                    const double own = std::sqrt(l[0] * l[0] + l[4] * l[4] + l[8] * l[8]), to = own > 1e-9 ? n.second.scale_at(q.start, own) / own : 1;
                    for (int k = 0; k < 12; k++) settled[n.first][(size_t)k] = (f32)(l[(size_t)k] * (k % 4 == 3 ? 1 : to));
                }
        if (!settled.empty()) po.node_local = &settled;
    }
    po.ref_root = path.rfind("meshes/sky/", 0) != 0; // T-ROOTXF: the sky is not placed by references
    if (!nif_parse(data, size, po, nif, err)) {
        if (!po.skinned) return false;
        po.skinned = false;  // unsupported skin data: retry skipping skinned shapes
        if (!nif_parse(data, size, po, nif, err)) return false;
    }
    if (po.skinned) {
        // Cloth banners and flags: the bind pose slants. They hang as the animation they always play starts; the few without
        // one by their nodes.
        const bool hanging = path.find("banner") != std::string::npos || path.find("wholdflag") != std::string::npos;
        std::map<std::string, std::array<f32, 12>> at_start;
        if (hanging) {
            seq::Sequence q;
            std::string why;
            if ((seq::File{std::vector<u8>(data, data + size), nif}).sequence(nullptr, q, why))
                for (const auto &n : q.nodes) {
                    const auto it = nif.node_local.find(n.first);
                    if (it == nif.node_local.end()) continue;
                    seq::M l = seq::wide(it->second);
                    n.second.at(q.start, l);
                    for (int k = 0; k < 12; k++) at_start[n.first][(size_t)k] = (f32)l[(size_t)k];
                }
            if (!at_start.empty()) {
                po.node_local = &at_start;
                nif = NifFile();
                if (!nif_parse(data, size, po, nif, err)) return false;
            }
        }
        for (NifGeom &g : nif.geoms) {
            if (!g.skinned) continue;
            // (that pose may slant too: Dragonsreach's long banners, citybannerwhiterun01insidetall, are placed 23 degrees off
            // the vertical to make up for it. Whichever of the two poses was the straighter one was taken, and they hung askew.)
            const f32 d = bake_skinned_static(g, hanging || opt.skinned_node_pose);
            out.stats.skinned_baked++;
            out.stats.skinned_pose_max_offset = std::max(out.stats.skinned_pose_max_offset, d);
        }
    }
    if (opt.balls) seq::geom_balls(std::vector<u8>(data, data + size), nif);
    if (opt.variant) apply_variant(nif, *opt.variant);
    if (opt.stack) { // the first is "Arrow:0", outside the quiver, the others "Arrow1" and on inside it
        const size_t all = nif.geoms.size();
        bool quiver = false;
        for (const NifGeom &g : nif.geoms) quiver |= g.parent_name == "ArrowQuiver";
        nif.geoms.erase(std::remove_if(nif.geoms.begin(), nif.geoms.end(), [&](const NifGeom &g) {
            u32 k = 0;
            int end = 0;
            if (std::sscanf(g.name.c_str(), "Arrow%1u%n", &k, &end) == 1 && end == (int)g.name.size() && k >= opt.stack) return true;
            return opt.stack == 1 && quiver && g.parent_name == "ArrowQuiver";
        }), nif.geoms.end());
        out.stats.picked += quiver ? (u32)(all - nif.geoms.size()) : 0;
    }
    if (opt.picked) {
        out.stats.picked = nif.switched;
        for (NifGeom &g : nif.geoms)
            if (!nif.switched && g.mat.has_alpha_prop && g.mat.alpha_flags & (1u << 9) && g.mat.alpha_threshold == 128) g.mat.alpha_threshold = 160, out.stats.picked++;
    }
    MeshStats pre = out.stats;
    if (!build_mesh(nif, path, opt, out, err)) return false;
    out.stats.skinned_baked = pre.skinned_baked;
    out.stats.picked = pre.picked;
    out.stats.skinned_pose_max_offset = pre.skinned_pose_max_offset;
    return true;
}

// osk-mesh --sun-split: per shape and triangle, 1 = the sun never reaches it because the model itself is in the way (the
// inside of a tower). Whichever way the model is turned: all directions at the heights Skyrim's light comes from (it
// never drops under 37 degrees). Empty = leave the model whole.
static std::vector<std::vector<u8>> sun_hidden(const NifFile &nif) {
    struct Face { u32 geom; f32 area, vis; sunb::Tri3 t; f32 n[3]; };
    std::vector<Face> faces;
    std::vector<sunb::Tri3> occ;
    for (u32 gi = 0; gi < nif.geoms.size(); gi++) {
        const NifGeom &g = nif.geoms[gi];
        if (classify_shape(g, false) != ShapeClass::Render || g.mat.shader_block == "BSEffectShaderProperty") continue;
        const bool blocks = !g.has_controller && !g.parent_animated && !g.billboard && !(g.mat.has_alpha_prop && (g.mat.alpha_flags & 0x201));
        for (size_t i = 0; i + 2 < g.tris.size(); i += 3) {
            Face f{};
            f.geom = gi;
            f32 vn[3] = {0, 0, 0};
            for (int k = 0; k < 3; k++) {
                std::memcpy(f.t.p[k].v, &g.pos[(size_t)g.tris[i + k] * 3], 12);
                if (!g.nrm.empty())
                    for (int c = 0; c < 3; c++) vn[c] += g.nrm[(size_t)g.tris[i + k] * 3 + c];
            }
            f.area = sunb::face(f.t, f.n);
            if (dot3(f.n, vn) < 0.f)
                for (f32 &c : f.n) c = -c;
            f.vis = -1.f;
            if (blocks && f.area > 0.f) occ.push_back(f.t);
            faces.push_back(f);
        }
    }
    if (faces.size() < 60 || occ.size() < 40) return {};
    sunb::Bvh bvh;
    bvh.build(std::move(occ));
    f32 ext = 0;
    for (int k = 0; k < 3; k++) ext = std::max(ext, bvh.hi()[k] - bvh.lo()[k]);
    if (ext < 250.f) return {};
    f32 dirs[37][3];
    u32 nd = 0;
    for (f32 el : {40.f, 58.f, 75.f})
        for (int a = 0; a < 12; a++, nd++) {
            const f32 e = el * 0.01745329f, z = (f32)a * 0.52359878f;
            dirs[nd][0] = std::cos(e) * std::sin(z), dirs[nd][1] = std::cos(e) * std::cos(z), dirs[nd][2] = std::sin(e);
        }
    dirs[nd][0] = dirs[nd][1] = 0.f, dirs[nd++][2] = 1.f;
    for (Face &f : faces) {
        if (f.area <= 0.f) continue;
        static const f32 w[4][3] = {{1 / 3.f, 1 / 3.f, 1 / 3.f}, {.7f, .15f, .15f}, {.15f, .7f, .15f}, {.15f, .15f, .7f}};
        u32 seen = 0, open = 0;
        for (u32 s = 0; s < (f.area > 2000.f ? 4u : 1u); s++) {
            f32 o[3];
            for (int k = 0; k < 3; k++) o[k] = w[s][0] * f.t.p[0].v[k] + w[s][1] * f.t.p[1].v[k] + w[s][2] * f.t.p[2].v[k] + f.n[k] * 2.f;
            for (u32 d = 0; d < nd; d++) {
                if (dot3(f.n, dirs[d]) < 0.08f) continue;
                seen++;
                open += !bvh.hit(o, dirs[d], ext * 2.f);
            }
        }
        if (seen) f.vis = (f32)open / (f32)seen;
    }
    // a neighbour's say, so the shade has no speckles; faces the sun cannot face go with theirs
    std::map<std::array<int, 3>, u32> ids;
    auto vid = [&](const f32 *p) { return ids.emplace(std::array<int, 3>{(int)std::lround(p[0] * 8), (int)std::lround(p[1] * 8), (int)std::lround(p[2] * 8)}, (u32)ids.size()).first->second; };
    std::map<std::pair<u32, u32>, std::vector<u32>> edges;
    for (u32 i = 0; i < faces.size(); i++) {
        u32 v[3];
        for (int k = 0; k < 3; k++) v[k] = vid(faces[i].t.p[k].v);
        for (int k = 0; k < 3; k++) edges[std::minmax(v[k], v[(k + 1) % 3])].push_back(i);
    }
    for (int pass = 0; pass < 3; pass++) {
        std::vector<f32> sum(faces.size(), 0.f);
        std::vector<u32> cnt(faces.size(), 0);
        for (const auto &e : edges)
            for (u32 a : e.second)
                for (u32 b : e.second)
                    if (a != b && faces[b].vis >= 0.f) sum[a] += faces[b].vis, cnt[a]++;
        for (u32 i = 0; i < faces.size(); i++) {
            if (faces[i].vis >= 0.f) sum[i] += 2.f * faces[i].vis, cnt[i] += 2;
            if (cnt[i]) faces[i].vis = sum[i] / (f32)cnt[i];
        }
    }
    std::vector<std::vector<u8>> out(nif.geoms.size());
    std::vector<f32> dark(out.size(), 0.f), all(out.size(), 0.f);
    f32 total = 0, kept = 0, floor = 0;
    for (const Face &f : faces) {
        const bool h = f.vis >= 0.f && f.vis < 0.4f;
        out[f.geom].push_back(h);
        all[f.geom] += f.area, total += f.area;
        if (h) dark[f.geom] += f.area, floor += f.n[2] > 0.5f ? f.area : 0.f;
    }
    for (size_t g = 0; g < out.size(); g++) { // a shape that is nearly all one or the other is left whole (each part is a draw)
        const bool one = dark[g] < all[g] * 0.15f, other = dark[g] > all[g] * 0.8f;
        if (one || other) std::fill(out[g].begin(), out[g].end(), (u8)other);
        kept += one ? 0.f : other ? all[g] : dark[g];
    }
    if (kept < total * 0.12f || (floor < 50000.f && kept < total * 0.3f)) return {}; // somewhere one can stand, not just under the eaves
    return out;
}

// issue #4: weapon blood. Skyrim's engine lays textures/blood/bloodedge01.dds over a weapon that struck flesh (no record
// names it; GMST fWeaponBloodLifetime / fWeaponBloodFadeDuration time it). Only one vanilla NIF draws it with a shape of
// its own (meshes/animobjects/animobjectexecutioneraxeroot.nif, BloodFx: SLSF2 Weapon_Blood). Every other model under
// meshes/weapons/ gets a shell like it here: the triangles of its lit shapes (not the scabbard, the "Scb" subtree) whose centre
// lies on the far 55% of the +Y length (weapons hold the grip at the origin, the blade or head along +Y, flat in XY)
// and that face the flat sides (|face normal z| > 0.35), pushed 0.05 units out along the normal, UVs projected on XY (v down the length, u across at the texture's 1:2
// aspect), with BloodFx's material. Bows, arrows, bolts, quivers and staves strike nothing in melee: none.
static std::vector<NifGeom> weapon_blood_shells(const NifFile &nif, const std::string &path) {
    std::vector<NifGeom> out;
    std::string p = path;
    for (char &c : p) c = (char)std::tolower((unsigned char)c), c = c == '\\' ? '/' : c;
    if (!starts_with(p, "meshes/weapons/")) return out;
    for (const char *no : {"bow", "arrow", "bolt", "quiver", "staff", "ammo"})
        if (p.find(no) != std::string::npos) return out;
    std::vector<const NifGeom *> src;
    f32 ymax = 0.f;
    for (const NifGeom &g : nif.geoms) {
        if (g.mat.flags2 & SLSF2_WEAPON_BLOOD) return {}; // its own
        std::string n = g.name;
        for (char &c : n) c = (char)std::tolower((unsigned char)c);
        if (g.tris.empty() || g.mat.kind != NifMaterial::LIGHTING || g.scabbard || classify_shape(g) != ShapeClass::Render)
            continue;
        src.push_back(&g);
        for (size_t v = 1; v < g.pos.size(); v += 3) ymax = std::max(ymax, g.pos[v]);
    }
    if (src.empty() || ymax < 8.f) return out;
    const f32 ycut = ymax * 0.45f, h = ymax - ycut, FLAT_NZ = 0.35f;
    NifGeom b;
    b.name = "WeaponBloodShell";
    b.block_type = "NiTriShape";
    NifMaterial &m = b.mat; // BloodFx's (animobjectexecutioneraxeroot.nif block 11 + NiAlphaProperty 12)
    m.kind = NifMaterial::EFFECT;
    m.shader_block = "BSEffectShaderProperty";
    m.flags1 = 0x8C000000u; // ZBuffer_Test, Decal, Dynamic_Decal
    m.flags2 = SLSF2_WEAPON_BLOOD;
    m.clamp_mode = 3;
    m.effect_source = "textures\\blood\\BloodEdge01.dds";
    m.effect_lighting_influence = 255;
    m.effect_falloff[0] = m.effect_falloff[1] = 1.f, m.effect_falloff[2] = m.effect_falloff[3] = 0.f;
    m.effect_soft_depth = 100.f;
    m.has_alpha_prop = true;
    m.alpha_flags = 0x1243; // (nifdump prints it in hex)
    m.alpha_threshold = 0;
    for (const NifGeom *g : src) {
        std::vector<s32> remap(g->pos.size() / 3, -1);
        for (size_t t = 0; t + 2 < g->tris.size(); t += 3) {
            const u32 *ix = &g->tris[t];
            if ((g->pos[ix[0] * 3 + 1] + g->pos[ix[1] * 3 + 1] + g->pos[ix[2] * 3 + 1]) < 3.f * ycut) continue;
            f32 e1[3], e2[3], fn[3]; // the flat of the blade / head only (|n.z| > 0.35): where the smear shows
            for (int c = 0; c < 3; c++) e1[c] = g->pos[ix[1] * 3 + c] - g->pos[ix[0] * 3 + c], e2[c] = g->pos[ix[2] * 3 + c] - g->pos[ix[0] * 3 + c];
            cross3(e1, e2, fn);
            if (!norm3(fn) || std::fabs(fn[2]) <= FLAT_NZ) continue;
            for (int k = 0; k < 3; k++) {
                const u32 v = ix[k];
                if (remap[v] < 0) {
                    remap[v] = (s32)(b.pos.size() / 3);
                    f32 n[3] = {0.f, 0.f, 1.f};
                    if (!g->nrm.empty()) std::memcpy(n, &g->nrm[v * 3], 12);
                    if (!norm3(n)) n[0] = n[1] = 0.f, n[2] = 1.f;
                    for (int c = 0; c < 3; c++) b.pos.push_back(g->pos[v * 3 + c] + n[c] * 0.05f), b.nrm.push_back(n[c]);
                    b.uv.push_back(0.5f + g->pos[v * 3] * 2.f / h);
                    b.uv.push_back((ymax - g->pos[v * 3 + 1]) / h);
                }
                b.tris.push_back((u32)remap[v]);
            }
        }
    }
    if (!b.tris.empty()) out.push_back(std::move(b));
    return out;
}

bool build_mesh(const NifFile &nif, const std::string &path, const MeshOptions &opt, MeshResult &out, std::string &err) {
    out = MeshResult();
    MeshStats &st = out.stats;
    st.skinned_skipped = nif.stats.skinned_skipped;
    st.collision_objects = nif.stats.collision_objects;
    st.hidden_skipped = nif.stats.hidden_skipped;
    st.root_xf_dropped = nif.stats.root_xf_dropped;
    st.particle_skipped = nif.stats.particle_skipped;
    st.unhandled_blocks = nif.stats.unhandled;
    st.block_types = nif.stats.block_types;
    bool lod = is_lod_mesh_path(path);

    // ---- materials + per-geometry vertices
    std::vector<OskMaterial> mats;
    std::vector<std::vector<MatAnimTrack>> mat_anim;  // [material] T-FXANIM tracks
    std::vector<Batch> batches;
    std::vector<std::vector<std::string>> mat_tex;
    bool any_nm = false;
    std::vector<u8> uv_shift_ok;  // per material: bit0 = u may shift by integers, bit1 = v
    struct Pending { const NifGeom *g; u16 batch; };
    std::vector<Pending> pend;
    std::map<std::tuple<u16, u16, u16>, u16> batch_of;  // (material, submesh flags, moving part) -> batch
    std::vector<const NifGeom *> bb_nodes;              // [v1.10] one per NiBillboardNode (its first shape)
    const bool parts = path.find("interface/lockpicking/") != std::string::npos;  // the menu turns its shapes one by one
    u32 cloud_shapes = 0;                          // BSSkyShaderProperty cloud shapes seen (sky_layer)
    const std::vector<NifGeom> blood = lod ? std::vector<NifGeom>() : weapon_blood_shells(nif, path); // issue #4
    std::vector<const NifGeom *> geoms;
    geoms.reserve(nif.geoms.size() + blood.size());
    for (const NifGeom &g : nif.geoms) geoms.push_back(&g);
    for (const NifGeom &g : blood) geoms.push_back(&g);
    st.weapon_blood_made = (u32)blood.size();
    for (const NifGeom *gp : geoms) {
        const NifGeom &g = *gp;
        if (g.tris.empty()) continue;
        if (opt.skip_non_render) {
            ShapeClass sc = classify_shape(g, lod);
            if (sc == ShapeClass::SkipEditorMarker) { st.skipped_editor_markers++; continue; }
            if (sc == ShapeClass::SkipEmitterMesh) { st.skipped_emitter_meshes++; continue; }
            if (sc == ShapeClass::SkipNoShader) { st.skipped_no_shader++; continue; }
        }
        u16 subflags = 0;
        if (g.billboard || g.ball.number >= 0) { subflags |= OSK_SUBMESH_BILLBOARD; st.billboard_shapes += g.billboard; }
        if (g.has_controller || g.parent_animated) { subflags |= OSK_SUBMESH_ANIMATED; st.animated_shapes++; }
        if (g.skinned) subflags |= OSK_SUBMESH_SKIN_BAKED;
        if (g.mat.kind == NifMaterial::EFFECT && (g.mat.flags2 & SLSF2_WEAPON_BLOOD)) {
            subflags |= OSK_SUBMESH_WEAPON_BLOOD;
            st.weapon_blood_shapes += &g >= nif.geoms.data() && &g < nif.geoms.data() + nif.geoms.size();
        }
        if (int k = -1, end = 0; opt.quivers) { // "Arrow:0" is the last one, "Arrow1".. go first
            if (g.name == "Arrow:0") k = 0;
            else if (std::sscanf(g.name.c_str(), "Arrow%2d%n", &k, &end) != 1 || end != (int)g.name.size()) k = -1;
            if (k >= 0 && k < 15) subflags |= (u16)((k + 1) << OSK_SUBMESH_ARROW_SHIFT);
        }
        std::vector<std::string> tex;
        OskMaterial m = build_material(g.mat, !g.col.empty(), lod, opt, tex, st);
        if (lod && !ends_with(path, ".btr") && (m.flags & OSK_MAT_MODEL_SPACE_NORMALS) &&
            !(g.mat.flags1 & SLSF1_MODEL_SPACE_NORMALS)) {
            // T-LODSNOW: the distant objects' normal maps are tangent-space; read as model-space they lit every rock as
            // if it faced the same way. Distant objects are lit by their vertex normals instead. Without the
            // flag, so the vertices get no tangents, but with the key: lodsnowpx_f decides with the map where the snow lies
            // (resource.c lod_snow_patch sets the flag on blocks with snow and takes the key from the others).
            m.flags &= ~(u32)(OSK_MAT_MODEL_SPACE_NORMALS | OSK_MAT_NORMAL_MAP);
            st.model_space_normals--;
        }
        u32 anim_flags = 0;  // T-FXANIM [v1.7]: shader controllers -> tracks (part of the material's identity)
        MatAnimStats anim_st;  // counted once per distinct material (below)
        std::vector<MatAnimTrack> anim;
        if (opt.matanim) anim = build_matanim_tracks(g.mat, m, anim_flags, anim_st);
        m.flags |= anim_flags;
        if ((m.flags & OSK_MAT_SKY) && m.sky_object == 3) {
            // cloud shapes: one layer per shape in scene-graph order (distinct material -> one submesh per layer)
            m.sky_layer = (u8)std::min<u32>(cloud_shapes++, 255);
        }
        st.shader_blocks[g.mat.shader_block.empty() ? "<none>" : g.mat.shader_block]++;
        u16 mi = 0xFFFF;
        for (size_t i = 0; i < mats.size(); i++)
            if (!std::memcmp(&mats[i], &m, sizeof m) && mat_anim[i] == anim) { mi = (u16)i; break; }
        if (mi == 0xFFFF) {
            if (mats.size() >= 0xFFFE) { err = "too many materials"; return false; }
            mi = (u16)mats.size();
            mats.push_back(m);
            mat_anim.push_back(anim);
            st.matanim.add(anim_st);
            // integer UV shifts are invisible under wrap addressing when uv' = uv*scale + offset keeps
            // integer steps integral (integer scale)
            auto integral = [](f32 v) { return std::fabs(v - std::round(v)) < 1e-6f; };
            u32 cm = g.mat.clamp_mode;
            u8 ok = 0;
            if ((cm == 2 || cm == 3) && integral(m.uv_scale[0])) ok |= 1;  // S wraps
            if ((cm == 1 || cm == 3) && integral(m.uv_scale[1])) ok |= 2;  // T wraps
            for (const MatAnimTrack &t : anim) {  // an animated UV scale makes integer shifts visible
                if (t.t.target == OSK_MATANIM_UV_SCALE_U) ok &= ~1;
                if (t.t.target == OSK_MATANIM_UV_SCALE_V) ok &= ~2;
            }
            uv_shift_ok.push_back(ok);
        }
        s32 bb = -1;  // [v1.10] each billboard node (or ball) turns on its own: its shapes get submeshes of their own
        if ((g.billboard || g.ball.number >= 0) && !lod) {
            for (size_t k = 0; k < bb_nodes.size(); k++)
                if (bb_nodes[k]->billboard_node == g.billboard_node && bb_nodes[k]->ball.number == g.ball.number) bb = (s32)k;
            if (bb < 0 && bb_nodes.size() < 0x7FFF) bb = (s32)bb_nodes.size(), bb_nodes.push_back(&g);
        }
        // a weapon's scabbard shares the blade's material: its own batch, so a drawn blade can leave it on the sheath
        const bool scb = !lod && g.scabbard;
        auto bk = std::make_tuple(mi, subflags,
                                  (u16)(parts ? pend.size() : bb >= 0 ? 0x8000u | (u32)bb : scb ? 0x4000u : 0u));
        auto bi = batch_of.find(bk);
        if (bi == batch_of.end()) {
            bi = batch_of.emplace(bk, (u16)batches.size()).first;
            batches.push_back(Batch{mi, subflags, {}, {}, bb, scb});
        }
        for (auto &t : tex) {
            out.textures.insert(t);
            if (g_mesh_textures) g_mesh_textures->insert(t);
        }
        // Model-space LOD normal maps need no tangents (the mesh stays STATIC); everything else with a normal map
        // keeps the STATIC_NM tangent frame (runtime LIT_NM programs expect it).
        if ((m.flags & OSK_MAT_NORMAL_MAP) && !(lod && (m.flags & OSK_MAT_MODEL_SPACE_NORMALS))) any_nm = true;
        pend.push_back({&g, bi->second});
    }
    if (pend.empty()) {
        err = (st.skipped_editor_markers || st.skipped_emitter_meshes || st.skipped_no_shader) ? "no renderable geometry" : "no static geometry";
        return false;
    }
    st.geoms = (u32)pend.size();

    const std::vector<std::vector<u8>> sun = opt.sun_split && !lod ? sun_hidden(nif) : std::vector<std::vector<u8>>();
    std::map<std::pair<u16, u16>, u16> dark_of;  // (batch, flags) -> the part of it out of the sun
    for (const Pending &pg : pend) {
        const NifGeom &g = *pg.g;
        Batch &b = batches[pg.batch];
        size_t nv = g.pos.size() / 3;
        st.src_vertices += (u32)nv;
        st.src_triangles += (u32)(g.tris.size() / 3);
        st.degenerate_dropped += g.degenerate_dropped;
        st.strips_geoms += g.from_strips;
        std::vector<f32> T, B;
        if (any_nm) compute_uv_frames(g, T, B);
        bool src_t = any_nm && !g.tan.empty() && !g.bitan.empty();
        const std::vector<f32> *sdu = kNifBitangentsAreDPDU ? &g.bitan : &g.tan;
        const std::vector<f32> *sdv = kNifBitangentsAreDPDU ? &g.tan : &g.bitan;
        bool use_src = src_t && opt.tangents != TangentSource::Computed;
        if (any_nm) (use_src ? st.tangents_from_source : st.tangents_computed)++;
        u32 base = (u32)b.verts.size();
        for (size_t i = 0; i < nv; i++) {
            V v{};
            std::memcpy(v.p, &g.pos[i * 3], 12);
            if (!g.nrm.empty()) std::memcpy(v.n, &g.nrm[i * 3], 12);
            else v.n[2] = 1.f;
            if (!norm3(v.n)) { v.n[0] = 0; v.n[1] = 0; v.n[2] = 1; }
            if (!g.uv.empty()) std::memcpy(v.uv, &g.uv[i * 2], 8);
            for (int k = 0; k < 2; k++) {
                // broken source UVs (seen in vanilla meshes, e.g. -132282) -> clamp into the finite half range
                if (!std::isfinite(v.uv[k])) { v.uv[k] = 0.f; st.uv_clamped++; }
                else if (std::fabs(v.uv[k]) > 65000.f) { v.uv[k] = std::copysign(65000.f, v.uv[k]); st.uv_clamped++; }
            }
            for (int k = 0; k < 3; k++)
                if (!std::isfinite(v.p[k])) { v.p[k] = 0.f; st.nonfinite_fixed++; }
            if (!g.col.empty()) std::memcpy(v.c, &g.col[i * 4], 16);
            else v.c[0] = v.c[1] = v.c[2] = v.c[3] = 1.f;
            if (!g.part.empty() && i < g.part.size()) v.part = g.part[i] + 1u;
            if (any_nm) {
                f32 t[3] = {T[i * 3], T[i * 3 + 1], T[i * 3 + 2]};
                f32 bt[3] = {B[i * 3], B[i * 3 + 1], B[i * 3 + 2]};
                // Gram-Schmidt computed tangent
                f32 d = dot3(t, v.n);
                for (int k = 0; k < 3; k++) t[k] -= v.n[k] * d;
                bool okt = norm3(t) && std::isfinite(t[0]) && std::isfinite(t[1]) && std::isfinite(t[2]);
                if (!(std::isfinite(bt[0]) && std::isfinite(bt[1]) && std::isfinite(bt[2]))) bt[0] = bt[1] = bt[2] = 0.f;
                if (src_t && okt) {
                    f32 a[3] = {(*sdu)[i * 3], (*sdu)[i * 3 + 1], (*sdu)[i * 3 + 2]};
                    f32 c[3] = {(*sdv)[i * 3], (*sdv)[i * 3 + 1], (*sdv)[i * 3 + 2]};
                    norm3(a);
                    norm3(c);
                    // validation uses the raw nif.xml arrays: tan = "Tangents", bitan = "Bitangents"
                    f32 rt[3] = {g.tan[i * 3], g.tan[i * 3 + 1], g.tan[i * 3 + 2]};
                    f32 rb[3] = {g.bitan[i * 3], g.bitan[i * 3 + 1], g.bitan[i * 3 + 2]};
                    norm3(rt);
                    norm3(rb);
                    f32 d1 = dot3(t, rt), d2 = dot3(t, rb);
                    if (std::isfinite(d1) && std::isfinite(d2)) {
                        st.tangent_compared++;
                        st.dot_tan_sum += d1;
                        st.dot_bitan_sum += d2;
                    }
                }
                f32 tt[3], bb[3];
                if (use_src) {
                    tt[0] = (*sdu)[i * 3]; tt[1] = (*sdu)[i * 3 + 1]; tt[2] = (*sdu)[i * 3 + 2];
                    bb[0] = (*sdv)[i * 3]; bb[1] = (*sdv)[i * 3 + 1]; bb[2] = (*sdv)[i * 3 + 2];
                    f32 dd = dot3(tt, v.n);
                    for (int k = 0; k < 3; k++) tt[k] -= v.n[k] * dd;
                    if (!norm3(tt)) any_perp(v.n, tt);
                } else {
                    if (okt) std::memcpy(tt, t, 12);
                    else any_perp(v.n, tt);
                    std::memcpy(bb, bt, 12);
                }
                f32 nxt[3];
                cross3(v.n, tt, nxt);
                std::memcpy(v.t, tt, 12);
                v.t[3] = dot3(nxt, bb) < 0.f ? -1.f : 1.f;
            }
            b.verts.push_back(v);
        }
        const bool own = &g >= nif.geoms.data() && &g < nif.geoms.data() + nif.geoms.size(); // not a made shell
        const u8 *hid = !own || sun.empty() || sun[(size_t)(&g - nif.geoms.data())].empty() ? nullptr : sun[(size_t)(&g - nif.geoms.data())].data();
        if (!hid) {
            for (u32 ix : g.tris) b.idx.push_back(base + ix);
            continue;
        }
        std::vector<u32> lit, dark;
        for (size_t i = 0; i < g.tris.size(); i++) (hid[i / 3] ? dark : lit).push_back(g.tris[i]);
        for (u32 ix : lit) b.idx.push_back(base + ix);
        if (dark.empty()) continue;
        st.sun_tris += (u32)(dark.size() / 3);
        const auto bk = std::make_pair(pg.batch, (u16)(b.subflags | OSK_SUBMESH_NO_SUN));
        auto bi = dark_of.find(bk);
        if (bi == dark_of.end()) {
            bi = dark_of.emplace(bk, (u16)batches.size()).first;
            batches.push_back(Batch{batches[pg.batch].material, bk.second, {}, {}, batches[pg.batch].bb,
                                    batches[pg.batch].scb});
        }
        Batch &src = batches[pg.batch], &db = batches[bi->second]; // (push_back moved them)
        const u32 dbase = (u32)db.verts.size();
        db.verts.insert(db.verts.end(), src.verts.begin() + base, src.verts.end());
        for (u32 ix : dark) db.idx.push_back(dbase + ix);
    }

    // ---- split + optimise
    struct Sub { u16 mat; u16 subflags; std::vector<V> verts; std::vector<u32> idx; s32 bb = -1; bool scb = false; };
    std::vector<Sub> subs;
    const u32 kMaxV = 65535;
    for (Batch &b : batches) {
        if (b.idx.empty()) continue;
        std::vector<u32> remap(b.verts.size(), 0xFFFFFFFFu);
        Sub cur{b.material, b.subflags, {}, {}, b.bb, b.scb};
        std::vector<u32> touched;
        for (size_t i = 0; i + 2 < b.idx.size(); i += 3) {
            u32 need = 0;
            for (int k = 0; k < 3; k++) need += remap[b.idx[i + k]] == 0xFFFFFFFFu;
            if (cur.verts.size() + need > kMaxV) {
                subs.push_back(std::move(cur));
                cur = Sub{b.material, b.subflags, {}, {}, b.bb, b.scb};
                for (u32 t : touched) remap[t] = 0xFFFFFFFFu;
                touched.clear();
            }
            for (int k = 0; k < 3; k++) {
                u32 o = b.idx[i + k];
                if (remap[o] == 0xFFFFFFFFu) {
                    remap[o] = (u32)cur.verts.size();
                    cur.verts.push_back(b.verts[o]);
                    touched.push_back(o);
                }
                cur.idx.push_back(remap[o]);
            }
        }
        if (!cur.idx.empty()) subs.push_back(std::move(cur));
    }
    auto weld = [&](Sub &s) {  // T-E6: merge byte-identical vertices (V is 17 words, no padding): lossless
        std::vector<u32> remap(s.verts.size());
        size_t u = meshopt_generateVertexRemap(remap.data(), s.idx.data(), s.idx.size(), s.verts.data(), s.verts.size(),
                                               sizeof(V));
        if (u < s.verts.size()) {
            std::vector<V> wv(u);
            meshopt_remapVertexBuffer(wv.data(), s.verts.data(), s.verts.size(), sizeof(V), remap.data());
            meshopt_remapIndexBuffer(s.idx.data(), s.idx.data(), s.idx.size(), remap.data());
            st.weld_removed += (u32)(s.verts.size() - u);
            s.verts.swap(wv);
        }
    };
    for (Sub &s : subs) {
        if (opt.weld && opt.optimize) weld(s);  // before the UV shifts: split islands that share vertices stay one component
        // Re-centre UVs by an integer (lossless under wrap) to keep half-float precision, per connected component and
        // around the MEDIAN: vanilla meshes carry single garbage vertices (wrguardhouse01: u = -132282, wrjorvaskr01:
        // -926..398), and the middle of such a submesh-wide range moved every good vertex to a place where a half
        // float has no fraction bits left (whole walls smeared).
        u8 ok = uv_shift_ok[s.mat];
        if (ok && !s.verts.empty()) {
            std::vector<u32> par(s.verts.size());
            for (u32 i = 0; i < par.size(); i++) par[i] = i;
            auto find = [&](u32 x) { while (par[x] != x) x = par[x] = par[par[x]]; return x; };
            for (size_t i = 0; i + 2 < s.idx.size(); i += 3)
                for (int k = 1; k < 3; k++) {
                    u32 ra = find(s.idx[i]), rb = find(s.idx[i + k]);
                    if (ra != rb) par[std::max(ra, rb)] = std::min(ra, rb);
                }
            std::unordered_map<u32, std::vector<u32>> comps;
            for (u32 i = 0; i < par.size(); i++) comps[find(i)].push_back(i);
            std::vector<f32> vals;
            for (auto &kv : comps)
                for (int k = 0; k < 2; k++) {
                    if (!(ok & (1 << k))) continue;
                    vals.clear();
                    for (u32 i : kv.second) vals.push_back(s.verts[i].uv[k]);
                    std::nth_element(vals.begin(), vals.begin() + vals.size() / 2, vals.end());
                    f32 sh = std::trunc(vals[vals.size() / 2]); // toward zero: 0..1 ranges stay put
                    if (sh == 0.f) continue;
                    for (u32 i : kv.second) s.verts[i].uv[k] -= sh;
                    st.uv_recentered++;
                }
        }
        // zero-area count
        for (size_t i = 0; i + 2 < s.idx.size(); i += 3) {
            const f32 *a = s.verts[s.idx[i]].p, *b = s.verts[s.idx[i + 1]].p, *c = s.verts[s.idx[i + 2]].p;
            f32 e1[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]}, e2[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]}, x[3];
            cross3(e1, e2, x);
            if (dot3(x, x) < 1e-12f) st.zero_area_tris++;
        }
        meshopt_VertexCacheStatistics before = meshopt_analyzeVertexCache(s.idx.data(), s.idx.size(), s.verts.size(), 32, 0, 0);
        st.acmr_before_sum += before.acmr * (s.idx.size() / 3);
        if (!opt.optimize) {
            st.acmr_after_sum += before.acmr * (s.idx.size() / 3);
            continue;
        }
        if (opt.weld) weld(s);
        std::vector<u32> tmp(s.idx.size());
        meshopt_optimizeVertexCache(tmp.data(), s.idx.data(), s.idx.size(), s.verts.size());
        if (opt.overdraw)
            meshopt_optimizeOverdraw(s.idx.data(), tmp.data(), tmp.size(), s.verts[0].p, s.verts.size(), sizeof(V), 1.05f);
        else
            s.idx.swap(tmp);
        std::vector<V> nv(s.verts.size());
        size_t n = meshopt_optimizeVertexFetch(nv.data(), s.idx.data(), s.idx.size(), s.verts.data(), s.verts.size(), sizeof(V));
        nv.resize(n);
        s.verts.swap(nv);
        meshopt_VertexCacheStatistics after = meshopt_analyzeVertexCache(s.idx.data(), s.idx.size(), s.verts.size(), 32, 0, 0);
        st.acmr_after_sum += after.acmr * (s.idx.size() / 3);
        st.acmr16_after_sum += meshopt_analyzeVertexCache(s.idx.data(), s.idx.size(), s.verts.size(), 16, 0, 0).acmr *
                               (s.idx.size() / 3);
    }

    // Parse LOD block level (4 / 8 / 16 / 32) from filename when --lod-blocks is active.
    int block_level = 0, block_x = 0, block_y = 0, block_name_end = 0;
    const std::string filename = path.substr(path.find_last_of('/') + 1);
    const bool is_btr = ends_with(path, ".btr");
    const bool is_bto = ends_with(path, ".bto");
    const bool block = lod && opt.lod_blocks && (is_btr || is_bto);  // T-D1
    if (block) {
        int lv = 0, bx = 0, by = 0, ne = 0;
        if (std::sscanf(filename.c_str(), is_btr ? "%*[^.].%d.%d.%d.btr%n" : "%*[^.].%d.%d.%d.bto%n", &lv, &bx, &by, &ne) == 3 &&
            ne == (int)filename.size()) {
            block_level = lv; block_x = bx; block_y = by; block_name_end = ne;
        }
    }
    // Far horizon LOD blocks (L16 .bto and L32 .btr) are only viewed from >= 3.6 / 10 cells away: pre-simplify and compact
    // their base geometry, keeping every surviving vertex exact for osk-lodsnow. The limit is in world units, not a part of
    // the block: this is what is drawn at full detail, so it may be off by no more than ~3 px where the block first shows
    // (0.05 px a unit at 3.6 cells). 3 % of a 65536 unit block were 2000 units: half the cliffs of every far mountain gone.
    // On .bto blocks, meshopt_SimplifyPrune removes tiny sub-pixel disconnected rocks/props while preserving mountains/castles.
    if (opt.optimize && block && ((is_bto && block_level >= 16) || (is_btr && block_level >= 32))) {
        const unsigned base_flags = meshopt_SimplifyErrorAbsolute |
                                    (is_btr ? meshopt_SimplifyLockBorder : meshopt_SimplifyPrune);
        const f32 base_err = is_bto ? 64.f : 160.f;
        const f32 base_nw = 0.004f; /* ext is 65k..131k u; keep normal weight proportional so error stays geometric */
        for (Sub &s : subs) {
            if (s.idx.size() < 96) continue;
            u32 mf = s.mat < mats.size() ? mats[s.mat].flags : 0;
            const bool is_water = (mf & OSK_MAT_WATER) != 0;
            if ((mf & (OSK_MAT_ALPHA_BLEND | OSK_MAT_EFFECT)) && !is_water) continue;
            f32 bmn[3] = {1e30f, 1e30f, 1e30f}, bmx[3] = {-1e30f, -1e30f, -1e30f};
            std::vector<f32> pos(s.verts.size() * 3), att(s.verts.size() * 6);
            for (size_t vi = 0; vi < s.verts.size(); vi++) {
                for (int k = 0; k < 3; k++) {
                    pos[vi * 3 + k] = s.verts[vi].p[k];
                    att[vi * 6 + k] = s.verts[vi].n[k];
                    att[vi * 6 + 3 + k] = s.verts[vi].c[k];
                    bmn[k] = std::min(bmn[k], s.verts[vi].p[k]);
                    bmx[k] = std::max(bmx[k], s.verts[vi].p[k]);
                }
            }
            f32 ext = std::max(bmx[0] - bmn[0], std::max(bmx[1] - bmn[1], bmx[2] - bmn[2]));
            if (!(ext > 0.f)) continue;
            const size_t tgt = is_water ? std::max<size_t>((size_t)(s.idx.size() * 0.05f) / 3 * 3, 12) : 12; // the error decides
            std::vector<u32> outi(s.idx.size());
            f32 e = 0;
            const f32 nw[6] = {base_nw, base_nw, base_nw, base_nw, base_nw, base_nw};
            size_t r = (!is_water && opt.lod_normal_weight > 0)
                           ? meshopt_simplifyWithAttributes(outi.data(), s.idx.data(), s.idx.size(), pos.data(), s.verts.size(), 12,
                                                            att.data(), 24, nw, 6, nullptr, tgt, base_err, base_flags, &e)
                           : meshopt_simplify(outi.data(), s.idx.data(), s.idx.size(), pos.data(), s.verts.size(), 12, tgt,
                                              is_water ? 0.005f * ext : base_err, base_flags, &e);
            if (r >= 3 && r < s.idx.size()) {
                outi.resize(r);
                std::vector<u32> vc(r);
                meshopt_optimizeVertexCache(vc.data(), outi.data(), r, s.verts.size());
                std::vector<V> nv(s.verts.size());
                size_t n = meshopt_optimizeVertexFetch(nv.data(), vc.data(), r, s.verts.data(), s.verts.size(), sizeof(V));
                nv.resize(n);
                s.verts.swap(nv);
                s.idx.swap(vc);
            }
        }
    }

    // ---- [v1.5] per-mesh LOD levels (T-E6): all submeshes simplified together over their final vertices.
    // Translucent submeshes (alpha blend / effect / water: glow cards, light shafts, haze) are not simplified: their
    // look depends on texture falloff over the whole card, not on geometric error, so every level repeats their base
    // indices (osk-view diff: simplified glow cards vanished at 1 px). Exception: flat .btr LOD water planes simplify
    // cleanly with LockBorder (zero geometric error, eliminates 1000-tri flat water grids at L32).
    std::vector<std::vector<u32>> lod_idx[OSK_MESH_MAX_LODS];  // [level][submesh] submesh-local indices
    u32 nlod = 0;
    f32 lod_err[OSK_MESH_MAX_LODS] = {0, 0};
    {
        size_t tot_tris = 0, tot_v = 0, kept_tris = 0;
        std::vector<u8> keep(subs.size(), 0);
        for (size_t si = 0; si < subs.size(); si++) {
            const Sub &s = subs[si];
            u32 mf = s.mat < mats.size() ? mats[s.mat].flags : 0;
            const bool keep_water = !(block && is_btr);
            keep[si] = (mf & (OSK_MAT_ALPHA_BLEND | OSK_MAT_EFFECT | (keep_water ? OSK_MAT_WATER : 0u))) != 0;
            if (!keep[si]) tot_tris += s.idx.size() / 3;
            else kept_tris += s.idx.size() / 3;
            tot_v += s.verts.size();
        }
        const unsigned simp_flags = meshopt_SimplifyErrorAbsolute | (block && is_btr ? meshopt_SimplifyLockBorder : 0u);
        const f32 min_gain = block ? opt.lod_block_min_gain : opt.lod_min_gain;
        f32 blk_ratio[2] = {opt.lod_block_ratio[0], opt.lod_block_ratio[1]};
        f32 blk_err[2] = {opt.lod_error[0], opt.lod_error[1]};
        f32 blk_nw = opt.lod_normal_weight;
        if (block) {
            if (block_level <= 4) {
                blk_ratio[0] = 0.60f; blk_ratio[1] = 0.35f;
                blk_err[0] = 0.02f;   blk_err[1] = 0.06f;
                blk_nw = is_btr ? 0.02f : 0.04f;
            } else if (block_level == 8) {
                blk_ratio[0] = 0.45f; blk_ratio[1] = 0.20f;
                blk_err[0] = 0.03f;   blk_err[1] = 0.08f;
                blk_nw = is_btr ? 0.01f : 0.02f;
            } else if (block_level == 16 && is_btr) {
                blk_ratio[0] = 0.45f; blk_ratio[1] = 0.20f;
                blk_err[0] = 0.04f;   blk_err[1] = 0.10f;
                blk_nw = 0.005f;
            } else { /* L16 .bto or L32 .btr (already base-compacted above) */
                blk_ratio[0] = 0.50f; blk_ratio[1] = 0.25f;
                blk_err[0] = 0.05f;   blk_err[1] = 0.12f;
                blk_nw = 0.003f;
            }
        }
        if (opt.optimize && opt.lod_levels && (!lod || block) && !subs.empty() && tot_tris >= opt.lod_min_tris) {
            std::vector<f32> pos(tot_v * 3), att(tot_v * 6);  // att: normal xyz + vertex colour rgb (baked AO)
            std::vector<u32> owner(tot_v), base(subs.size()), idx;
            f32 bmn[3] = {1e30f, 1e30f, 1e30f}, bmx[3] = {-1e30f, -1e30f, -1e30f};
            u32 vb = 0;
            for (size_t si = 0; si < subs.size(); si++) {
                base[si] = vb;
                for (const V &v : subs[si].verts) {
                    for (int k = 0; k < 3; k++) {
                        pos[(size_t)vb * 3 + k] = v.p[k];
                        att[(size_t)vb * 6 + k] = v.n[k];
                        att[(size_t)vb * 6 + 3 + k] = v.c[k];
                        bmn[k] = std::min(bmn[k], v.p[k]);
                        bmx[k] = std::max(bmx[k], v.p[k]);
                    }
                    owner[vb++] = (u32)si;
                }
                if (!keep[si])
                    for (u32 ix : subs[si].idx) idx.push_back(base[si] + ix);
            }
            f32 ext = std::max(bmx[0] - bmn[0], std::max(bmx[1] - bmn[1], bmx[2] - bmn[2]));
            std::vector<u32> prev = idx, outi(idx.size());
            u32 levels = std::min<u32>(opt.lod_levels, OSK_MESH_MAX_LODS);
            for (u32 L = 0; L < levels && ext > 0; L++) {
                f32 e = 0;
                size_t tgt = (size_t)(idx.size() * (block ? blk_ratio[L] : opt.lod_ratio[L])) / 3 * 3;
                const f32 err_lim = (block ? blk_err[L] : opt.lod_error[L]) * ext;
                const f32 w = block ? blk_nw : opt.lod_normal_weight, nw[6] = {w, w, w, w, w, w};
                const unsigned lf = simp_flags | (block && is_bto && (block_level >= 8 || L >= 1) ? meshopt_SimplifyPrune : 0u);
                size_t r = w > 0
                               ? meshopt_simplifyWithAttributes(outi.data(), prev.data(), prev.size(), pos.data(), tot_v, 12,
                                                                att.data(), 24, nw, 6, nullptr, tgt, err_lim,
                                                                lf, &e)
                               : meshopt_simplify(outi.data(), prev.data(), prev.size(), pos.data(), tot_v, 12, tgt,
                                                  err_lim, lf, &e);
                if ((f32)r > (1.0f - min_gain) * (f32)prev.size()) break;  // not worth a level
                std::vector<std::vector<u32>> per(subs.size());
                bool cross = false;
                for (size_t t = 0; t + 2 < r; t += 3) {
                    u32 o = owner[outi[t]];
                    if (owner[outi[t + 1]] != o || owner[outi[t + 2]] != o) { cross = true; break; }
                    for (int k = 0; k < 3; k++) per[o].push_back(outi[t + k] - base[o]);
                }
                if (cross) { st.warnings.push_back("lod: triangle across submeshes, LODs dropped"); nlod = 0; break; }
                for (size_t si = 0; si < subs.size(); si++) {
                    if (keep[si]) { per[si] = subs[si].idx; continue; }  // already vertex-cache ordered
                    if (per[si].empty()) continue;
                    std::vector<u32> o(per[si].size());
                    meshopt_optimizeVertexCache(o.data(), per[si].data(), per[si].size(), subs[si].verts.size());
                    per[si].swap(o);
                }
                lod_idx[L].swap(per);
                lod_err[L] = std::max(e, L ? lod_err[L - 1] : 0.f);
                prev.assign(outi.begin(), outi.begin() + (long)r);
                nlod = L + 1;
                st.lod_tris[L] = (u32)(r / 3 + kept_tris);  // drawn tris at this level (kept translucent included)
                st.lod_error[L] = lod_err[L];
            }
            st.lod_levels = nlod;
        }
    }

    // ---- bounds + quantisation
    f32 mn[3] = {1e30f, 1e30f, 1e30f}, mx[3] = {-1e30f, -1e30f, -1e30f};
    size_t total_v = 0, total_i = 0;
    for (Sub &s : subs) {
        total_v += s.verts.size();
        total_i += s.idx.size();
        for (V &v : s.verts)
            for (int k = 0; k < 3; k++) { mn[k] = std::min(mn[k], v.p[k]); mx[k] = std::max(mx[k], v.p[k]); }
    }
    if (subs.size() > 0xFFFF) { err = "too many submeshes"; return false; }
    f32 scale[3], bias[3];
    for (int k = 0; k < 3; k++) {
        bias[k] = (mn[k] + mx[k]) * 0.5f;
        f32 half = (mx[k] - mn[k]) * 0.5f;
        scale[k] = half > 0 ? half / 32767.f : 1.f / 32767.f;
        st.quant_step[k] = scale[k];
        st.src_min[k] = mn[k];
        st.src_max[k] = mx[k];
    }
    // v1.9: partition the already simplified lists: preserves v1.5 error bounds, topology, and material seams.
    // Cache optimize within each cell AFTER partitioning; never reorder across a cell boundary afterwards.
    if (!block) {
        std::sscanf(filename.c_str(), "%*[^.].%d.%d.%d.bto%n", &block_level, &block_x, &block_y, &block_name_end);
    }
    const bool cell_ranges = opt.lod_cell_ranges && is_bto && block_name_end == (int)filename.size() && block_level == 4;
    std::vector<OskMeshCellRange> cell_table;
    if (cell_ranges) {
        cell_table.resize((1u + nlod) * subs.size());
        for (u32 l = 0; l <= nlod; l++)
            for (size_t si = 0; si < subs.size(); si++) {
                auto &idx = l ? lod_idx[l - 1][si] : subs[si].idx;
                std::vector<u32> buckets[16];
                for (size_t t = 0; t < idx.size(); t += 3) {
                    // The game tags every distant object with the cell it belongs to and hides it with that cell, however
                    // far it reaches into the next ones (28 % of all distant triangles lie in another cell than theirs).
                    const u32 part = subs[si].verts[idx[t]].part;
                    if (part && part <= 16u) {
                        auto &own = buckets[((part - 1u) & 3u) * 4u + ((part - 1u) >> 2)];
                        own.insert(own.end(), idx.begin() + t, idx.begin() + t + 3);
                        continue;
                    }
                    int xy[2];
                    for (int k = 0; k < 2; k++) {
                        // Assign the final encoded triangle: quantization can move a centroid across an exact edge.
                        double center = 0.;
                        for (u32 v = 0; v < 3; v++) {
                            f32 p = subs[si].verts[idx[t + v]].p[k];
                            f32 q = std::max(-32767.f, std::min(32767.f, std::round((p - bias[k]) / scale[k])));
                            center += q * scale[k] + bias[k];
                        }
                        center /= 3.;
                        xy[k] = std::max(0, std::min(3, (int)std::floor(center / 4096. - (k ? block_y : block_x))));
                    }
                    auto &b = buckets[xy[1] * 4 + xy[0]];
                    b.insert(b.end(), idx.begin() + t, idx.begin() + t + 3);
                }
                if (!l) {
                    st.acmr_after_sum -= meshopt_analyzeVertexCache(idx.data(), idx.size(), subs[si].verts.size(), 32, 0, 0).acmr * (idx.size() / 3);
                    if (opt.optimize) st.acmr16_after_sum -= meshopt_analyzeVertexCache(idx.data(), idx.size(), subs[si].verts.size(), 16, 0, 0).acmr * (idx.size() / 3);
                }
                idx.clear();
                auto &offsets = cell_table[l * subs.size() + si].offsets;
                for (u32 c = 0; c < 16; c++) {
                    offsets[c] = (u32)idx.size();
                    auto &b = buckets[c];
                    size_t start = idx.size();
                    idx.insert(idx.end(), b.begin(), b.end());
                    if (opt.optimize && !b.empty())
                        meshopt_optimizeVertexCache(idx.data() + start, b.data(), b.size(), subs[si].verts.size());
                }
                offsets[16] = (u32)idx.size();
                if (!l) {
                    st.acmr_after_sum += meshopt_analyzeVertexCache(idx.data(), idx.size(), subs[si].verts.size(), 32, 0, 0).acmr * (idx.size() / 3);
                    if (opt.optimize) st.acmr16_after_sum += meshopt_analyzeVertexCache(idx.data(), idx.size(), subs[si].verts.size(), 16, 0, 0).acmr * (idx.size() / 3);
                }
            }
    }

    u32 fmtv = any_nm ? OSK_VF_STATIC_NM : OSK_VF_STATIC;
    u32 stride = osk_vertex_stride(fmtv);
    st.vertex_format = fmtv;

    OskMeshHeader h{};
    h.magic = OSK_MESH_MAGIC;
    h.version = OSK_MESH_VERSION;
    h.vertex_format = (u16)fmtv;
    h.vertex_count = (u32)total_v;
    h.index_count = (u32)total_i;
    h.submesh_count = (u16)subs.size();
    h.material_count = (u16)mats.size();
    h.vertex_stride = (u16)stride;
    h.submesh_offset = OSK_ALIGN_UP((u32)sizeof(OskMeshHeader), 16u);
    h.material_offset = OSK_ALIGN_UP(h.submesh_offset + (u32)(sizeof(OskSubmesh) * subs.size()), 16u);
    h.vertex_offset = OSK_ALIGN_UP(h.material_offset + (u32)(sizeof(OskMaterial) * mats.size()), 16u);
    h.index_offset = OSK_ALIGN_UP(h.vertex_offset + (u32)(stride * total_v), 16u);
    size_t total_lod_i = 0;
    for (u32 L = 0; L < nlod; L++)
        for (const auto &v : lod_idx[L]) total_lod_i += v.size();
    u32 total = OSK_ALIGN_UP(h.index_offset + (u32)(2 * (total_i + total_lod_i)), 16u);
    u32 lod_table_off = 0;
    if (nlod || cell_ranges) {  // [v1.5/v1.9] OskMeshLodTable + OskMeshLodRange[nlod][submesh_count]
        lod_table_off = total;
        total = OSK_ALIGN_UP(total + (u32)sizeof(OskMeshLodTable) + (u32)(sizeof(OskMeshLodRange) * nlod * subs.size()), 16u);
        if (nlod) h.flags |= OSK_MESH_F_LODS;
        h.reserved[0] = lod_table_off;
    }
    u32 cell_off = 0;
    if (cell_ranges) {
        cell_off = total;
        total = OSK_ALIGN_UP(total + (u32)(cell_table.size() * sizeof(OskMeshCellRange)), 16u);
        h.flags |= OSK_MESH_F_LODCELLS;
        st.lod_cell_bytes = (u32)(cell_table.size() * sizeof(OskMeshCellRange));
    }
    std::vector<u8> anim_table = write_matanim_table(mat_anim);  // T-FXANIM [v1.7]
    u32 anim_off = 0;
    if (!anim_table.empty()) {
        anim_off = total;
        total = OSK_ALIGN_UP(total + (u32)anim_table.size(), 16u);
        h.flags |= OSK_MESH_F_MATANIM;
        h.reserved[1] = anim_off;
        for (const auto &v : mat_anim) st.matanim_materials += !v.empty();
    }
    // [v1.10] billboard frames: one per billboard submesh, then the footer as the payload's last 16 bytes
    std::vector<OskMeshBillboard> bbs;
    for (size_t si = 0; si < subs.size(); si++) {
        const Sub &sb = subs[si];
        if (sb.bb < 0) continue;
        const NifGeom &g = *bb_nodes[(size_t)sb.bb];
        const f32 *m = g.billboard_xf;
        OskMeshBillboard r{};
        r.submesh = (u16)si;
        if (!g.billboard) {
            const NifBall &b = g.ball;
            r.mode = OSK_BILLBOARD_BALL;
            std::memcpy(r.pivot, b.at, sizeof b.at);
            r.facing[0] = b.radius, r.facing[1] = b.mass, r.facing[2] = b.friction;
            r.up[0] = b.restitution, r.up[1] = b.lin_damp, r.up[2] = b.ang_damp;
            bbs.push_back(r);
            st.billboard_submeshes++;
            continue;
        }
        r.nif_mode = (u8)std::min<u16>(g.billboard_mode, 255);
        r.mode = (g.billboard_mode == 1 || g.billboard_mode == 5 || g.billboard_mode == 9) ? OSK_BILLBOARD_UP : OSK_BILLBOARD_FACE;
        r.pivot[0] = m[3], r.pivot[1] = m[7], r.pivot[2] = m[11];
        // The game turns the node's Z to the camera with its Y up or, in mode 5, its Y to it with Z up.
        const int f = g.billboard_mode == 5 ? 1 : 2;
        f32 fa[3] = {m[f], m[4 + f], m[8 + f]}, ua[3] = {m[3 - f], m[7 - f], m[11 - f]};
        if (!norm3(fa)) fa[0] = 0.f, fa[1] = f == 1, fa[2] = f == 2;
        if (f == 1) {  // and mirrors that card: the side of its faces is the one to be seen
            f32 nsum[3] = {0, 0, 0};
            for (const Sub &o : subs)
                if (o.bb == sb.bb)
                    for (const V &v : o.verts) for (int c = 0; c < 3; c++) nsum[c] += v.n[c];
            if (dot3(nsum, fa) < 0.f) for (int c = 0; c < 3; c++) fa[c] = -fa[c];
        }
        const f32 d = dot3(ua, fa);
        for (int c = 0; c < 3; c++) ua[c] -= fa[c] * d;
        if (!norm3(ua)) any_perp(fa, ua);
        std::memcpy(r.facing, fa, sizeof fa);
        std::memcpy(r.up, ua, sizeof ua);
        bbs.push_back(r);
        st.billboard_submeshes++;
    }
    u32 bb_off = 0;
    if (!bbs.empty()) {
        bb_off = total;
        total = OSK_ALIGN_UP(total + (u32)(bbs.size() * sizeof(OskMeshBillboard)), 16u) + (u32)sizeof(OskMeshBillboardFooter);
        h.flags |= OSK_MESH_F_BILLBOARDS;
    }
    for (int k = 0; k < 3; k++) { h.pos_scale[k] = scale[k]; h.pos_bias[k] = bias[k]; }
    out.payload.assign(total, 0);
    u8 *P = out.payload.data();

    f32 omn[3] = {1e30f, 1e30f, 1e30f}, omx[3] = {-1e30f, -1e30f, -1e30f};
    std::vector<V> deq_all;
    deq_all.reserve(total_v);
    u32 vfirst = 0, ifirst = 0;
    st.uv_min[0] = st.uv_min[1] = 1e30f;
    st.uv_max[0] = st.uv_max[1] = -1e30f;
    for (size_t si = 0; si < subs.size(); si++) {
        Sub &s = subs[si];
        OskSubmesh sm{};
        sm.vertex_first = vfirst;
        sm.vertex_count = (u32)s.verts.size();
        sm.index_first = ifirst;
        sm.index_count = (u32)s.idx.size();
        sm.material = s.mat;
        sm.flags = s.subflags;
        std::vector<V> deq(s.verts.size());
        f32 smn[3] = {1e30f, 1e30f, 1e30f}, smx[3] = {-1e30f, -1e30f, -1e30f};
        for (size_t i = 0; i < s.verts.size(); i++) {
            const V &v = s.verts[i];
            u8 *dst = P + h.vertex_offset + (size_t)(vfirst + i) * stride;
            s16 q[4] = {0, 0, 0, 0};
            for (int k = 0; k < 3; k++) {
                f32 qq = std::round((v.p[k] - bias[k]) / scale[k]);
                q[k] = (s16)std::max(-32767.f, std::min(32767.f, qq));
                f32 dp = q[k] * scale[k] + bias[k];
                st.quant_max_err = std::max(st.quant_max_err, std::fabs(dp - v.p[k]));
                deq[i].p[k] = dp;
                omn[k] = std::min(omn[k], dp);
                omx[k] = std::max(omx[k], dp);
                smn[k] = std::min(smn[k], dp);
                smx[k] = std::max(smx[k], dp);
            }
            std::memcpy(dst, q, 8);
            s8 n8[4] = {snorm8(v.n[0]), snorm8(v.n[1]), snorm8(v.n[2]), 0};
            std::memcpy(dst + 8, n8, 4);
            // (a corner or two in Helgen's burnt rubble and a guard tower's scaffold lie past what a half can hold: no infinity)
            u16 uv16[2] = {f32_to_f16(std::clamp(v.uv[0], -65504.f, 65504.f)), f32_to_f16(std::clamp(v.uv[1], -65504.f, 65504.f))};
            for (int k = 0; k < 2; k++) {
                st.uv_min[k] = std::min(st.uv_min[k], v.uv[k]);
                st.uv_max[k] = std::max(st.uv_max[k], v.uv[k]);
                if (std::fabs(v.uv[k]) <= 1024.f)  // clamped garbage UVs excluded
                    st.uv_half_max_err = std::max(st.uv_half_max_err, std::fabs(f16_to_f32(uv16[k]) - v.uv[k]));
            }
            std::memcpy(dst + 12, uv16, 4);
            u8 c8[4] = {unorm8(v.c[0]), unorm8(v.c[1]), unorm8(v.c[2]), unorm8(v.c[3])};
            std::memcpy(dst + 16, c8, 4);
            if (fmtv == OSK_VF_STATIC_NM) {
                s8 t8[4] = {snorm8(v.t[0]), snorm8(v.t[1]), snorm8(v.t[2]), (s8)(v.t[3] < 0 ? -127 : 127)};
                std::memcpy(dst + 20, t8, 4);
            }
        }
        sphere_of(deq.data(), deq.size(), smn, smx, sm.sphere);
        for (size_t i = 0; i < s.idx.size(); i++) {
            u32 ix = s.idx[i];
            if (ix >= sm.vertex_count) st.index_errors++;
            u16 v16 = (u16)ix;
            std::memcpy(P + h.index_offset + (size_t)(ifirst + i) * 2, &v16, 2);
        }
        std::memcpy(P + h.submesh_offset + si * sizeof(OskSubmesh), &sm, sizeof sm);
        deq_all.insert(deq_all.end(), deq.begin(), deq.end());
        if (cell_ranges)
            for (u32 &off : cell_table[si].offsets) off += ifirst;
        vfirst += sm.vertex_count;
        ifirst += sm.index_count;
    }
    for (int k = 0; k < 3; k++) {
        h.bounds_min[k] = std::min(omn[k], mn[k]);
        h.bounds_max[k] = std::max(omx[k], mx[k]);
        st.out_min[k] = omn[k];
        st.out_max[k] = omx[k];
        st.bounds_err = std::max(st.bounds_err, std::max(std::fabs(omn[k] - mn[k]), std::fabs(omx[k] - mx[k])));
    }
    sphere_of(deq_all.data(), deq_all.size(), h.bounds_min, h.bounds_max, h.sphere);
    if (nlod || cell_ranges) {  // [v1.5/v1.9] LOD index ranges after the base indices, then the table
        OskMeshLodTable lt{};
        lt.magic = OSK_MESH_LOD_MAGIC;
        lt.reserved[0] = cell_off;
        lt.level_count = (u16)nlod;
        lt.submesh_count = (u16)subs.size();
        for (u32 L = 0; L < nlod; L++) lt.error[L] = lod_err[L];
        std::memcpy(P + lod_table_off, &lt, sizeof lt);
        u32 li = (u32)total_i;
        for (u32 L = 0; L < nlod; L++)
            for (size_t si = 0; si < subs.size(); si++) {
                const std::vector<u32> &v = lod_idx[L][si];
                OskMeshLodRange rg{li, (u32)v.size()};
                std::memcpy(P + lod_table_off + sizeof lt + (L * subs.size() + si) * sizeof rg, &rg, sizeof rg);
                for (size_t i = 0; i < v.size(); i++) {
                    if (v[i] >= subs[si].verts.size()) st.index_errors++;
                    u16 v16 = (u16)v[i];
                    std::memcpy(P + h.index_offset + (size_t)(li + i) * 2, &v16, 2);
                }
                if (cell_ranges)
                    for (u32 &off : cell_table[(L + 1) * subs.size() + si].offsets) off += li;
                li += (u32)v.size();
            }
    }
    if (cell_off) std::memcpy(P + cell_off, cell_table.data(), cell_table.size() * sizeof(OskMeshCellRange));
    if (anim_off) std::memcpy(P + anim_off, anim_table.data(), anim_table.size());
    if (bb_off) {  // [v1.10]
        std::memcpy(P + bb_off, bbs.data(), bbs.size() * sizeof(OskMeshBillboard));
        OskMeshBillboardFooter ft{OSK_MESH_BILLBOARD_MAGIC, bb_off, (u32)bbs.size(), 0};
        std::memcpy(P + total - sizeof ft, &ft, sizeof ft);
    }
    std::memcpy(P, &h, sizeof h);
    std::memcpy(P + h.material_offset, mats.data(), sizeof(OskMaterial) * mats.size());
    out.materials = mats;
    out.sub_scabbard.clear();
    for (const Sub &sb : subs) out.sub_scabbard.push_back(sb.scb);
    st.submeshes = (u32)subs.size();
    st.materials = (u32)mats.size();
    st.vertices = (u32)total_v;
    st.indices = (u32)total_i;
    return true;
}

std::string validate_oskm(const u8 *p, size_t n) {
    if (n < sizeof(OskMeshHeader)) return "short payload";
    OskMeshHeader h;
    std::memcpy(&h, p, sizeof h);
    if (h.magic != OSK_MESH_MAGIC) return "bad magic";
    if (h.version != OSK_MESH_VERSION) return "bad version";
    u32 stride = osk_vertex_stride(h.vertex_format);
    if (!stride || stride != h.vertex_stride) return "bad vertex format/stride";
    if ((h.submesh_offset | h.material_offset | h.vertex_offset | h.index_offset) & 15) return "unaligned section";
    if (h.submesh_offset + (size_t)h.submesh_count * sizeof(OskSubmesh) > n) return "submesh table out of range";
    if (h.material_offset + (size_t)h.material_count * sizeof(OskMaterial) > n) return "material table out of range";
    if (h.vertex_offset + (size_t)h.vertex_count * stride > n) return "vertex data out of range";
    if (h.index_offset + (size_t)h.index_count * 2 > n) return "index data out of range";
    u32 vsum = 0, isum = 0;
    for (u32 s = 0; s < h.submesh_count; s++) {
        OskSubmesh sm;
        std::memcpy(&sm, p + h.submesh_offset + s * sizeof sm, sizeof sm);
        if (sm.material >= h.material_count) return "submesh material out of range";
        if (sm.index_count % 3) return "index count not multiple of 3";
        if (sm.vertex_count > 65536) return "submesh too many vertices";
        if (sm.vertex_first + sm.vertex_count > h.vertex_count) return "submesh vertex range";
        if (sm.index_first + sm.index_count > h.index_count) return "submesh index range";
        for (u32 i = 0; i < sm.index_count; i++) {
            u16 ix;
            std::memcpy(&ix, p + h.index_offset + (size_t)(sm.index_first + i) * 2, 2);
            if (ix >= sm.vertex_count) return "index out of submesh range";
        }
        vsum += sm.vertex_count;
        isum += sm.index_count;
    }
    if (vsum != h.vertex_count || isum != h.index_count) return "submesh totals mismatch";
    if (h.flags & OSK_MESH_F_MATANIM) {  // [v1.7]
        std::string e = validate_matanim(p, n);
        if (!e.empty()) return e;
    }
    if ((h.flags & OSK_MESH_F_LODCELLS) && !osk_mesh_cell_table((const OskMeshHeader *)p, (u32)n))
        return "bad cell ranges";
    if (h.flags & OSK_MESH_F_BILLBOARDS) {  // [v1.10]
        u32 nb = 0;
        const OskMeshBillboard *bb = osk_mesh_billboards((const OskMeshHeader *)p, (u32)n, &nb);
        if (!bb) return "bad billboard table";
        for (u32 i = 0; i < nb; i++) {
            OskSubmesh sm;
            std::memcpy(&sm, p + h.submesh_offset + bb[i].submesh * sizeof sm, sizeof sm);
            if (!(sm.flags & OSK_SUBMESH_BILLBOARD)) return "billboard frame on a plain submesh";
        }
    }
    if (h.flags & OSK_MESH_F_LODS) {  // [v1.5]
        if (h.flags & OSK_MESH_F_SKINNED) return "lods on a skinned mesh";
        u32 to = h.reserved[0];
        if ((to & 15) || to + sizeof(OskMeshLodTable) > n) return "lod table out of range";
        OskMeshLodTable lt;
        std::memcpy(&lt, p + to, sizeof lt);
        if (lt.magic != OSK_MESH_LOD_MAGIC || !lt.level_count || lt.level_count > OSK_MESH_MAX_LODS ||
            lt.submesh_count != h.submesh_count)
            return "bad lod table";
        if (to + sizeof lt + (size_t)lt.level_count * lt.submesh_count * sizeof(OskMeshLodRange) > n) return "lod ranges out of range";
        for (u32 L = 0; L < lt.level_count; L++) {
            if (!(lt.error[L] >= 0.f) || (L && lt.error[L] < lt.error[L - 1])) return "lod error not non-decreasing";
            for (u32 s = 0; s < h.submesh_count; s++) {
                OskMeshLodRange rg;
                std::memcpy(&rg, p + to + sizeof lt + (L * h.submesh_count + s) * sizeof rg, sizeof rg);
                OskSubmesh sm;
                std::memcpy(&sm, p + h.submesh_offset + s * sizeof sm, sizeof sm);
                if (rg.index_count % 3) return "lod index count not multiple of 3";
                if (h.index_offset + ((size_t)rg.index_first + rg.index_count) * 2 > to) return "lod index range";
                for (u32 i = 0; i < rg.index_count; i++) {
                    u16 ix;
                    std::memcpy(&ix, p + h.index_offset + (size_t)(rg.index_first + i) * 2, 2);
                    if (ix >= sm.vertex_count) return "lod index out of submesh range";
                }
            }
        }
    }
    return std::string();
}

}  // namespace oska
