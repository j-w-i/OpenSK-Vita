// NIF -> OSKM: material mapping, merge by material, 65535-vertex split, meshoptimizer vertex-cache +
// overdraw + fetch optimisation, s16 position quantisation, half UVs, tangents.
#pragma once

#include "mesh_variants.h"
#include "matanim.h"
#include "nif.h"

#include <osk/mesh.h>

#include <array>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace oska {

// Proposed flag (interface change request): material uses a model-space normal map (_msn).
// Kept in an OskMaterial.flags bit the v1 contract leaves unused.
// OSK_MAT_MODEL_SPACE_NORMALS now lives in shared/include/osk/mesh.h

enum class TangentSource { Auto, Computed, Source };

struct MeshOptions {
    const oskv::Variant *variant = nullptr;        // MODS texture swaps of this model (mesh_variants.h)
    bool optimize = true;
    TangentSource tangents = TangentSource::Auto;  // Auto: use NIF tangents when present, else compute
    // OSK_SHADER_LOD meshes: drop normal maps. Default (v1.3): keep them; LOD normal maps are model-space, so the
    // material gets OSK_MAT_MODEL_SPACE_NORMALS and the mesh stays STATIC (no tangents).
    bool lod_drop_normal_maps = false;
    bool skip_non_render = true;                   // drop EditorMarker / emitter shapes (ShapeClass::Skip*)
    // Skinned shapes in static meshes (pine trees, banners, cobwebs, dead animals) are baked with the NIF's own
    // node pose into static geometry (OSK_SUBMESH_SKIN_BAKED). Actors go through osk-skin instead.
    bool bake_skinned = true;
    std::map<std::string, std::array<f32, 12>> pose; // nodes' places from an animation (books: open), baked in
    std::map<std::string, bool> shown;   // what that animation shows and hides (NifParseOptions::shown)
    std::vector<std::string> clips;      // the sequences it is placed in (prop_graph.h): their light and what they show; none: the converter's choice
    bool skinned_node_pose = false;  // bake with the NIF node pose instead of the bind pose (banners; --node-pose-list)
    // T-E6 vertex work (SGX543: vertex and fragment work do not overlap; cost ~ transformed vertices):
    bool weld = true;        // merge byte-identical vertices before the vertex-cache pass (lossless)
    bool overdraw = false;   // meshopt overdraw pass (pre-E6 default on; useless on a TBDR with HSR, costs ACMR)
    // [v1.5] per-mesh LOD levels (osk/mesh.h OskMeshLodTable) for full-detail statics (not .btr/.bto LOD blocks):
    // all submeshes simplified together (meshopt seams keep material/UV/normal boundaries crack-free).
    u32 lod_levels = 2;                  // 0 = none
    f32 lod_ratio[2] = {0.5f, 0.2f};     // target triangle fraction of full detail
    f32 lod_error[2] = {0.02f, 0.06f};   // error cap, fraction of the mesh's largest AABB extent
    u32 lod_min_tris = 64;               // meshes below this get no LODs
    // T-D1: also give the distant LOD blocks (.btr terrain, .bto objects) v1.5 LOD levels (--lod-blocks). The runtime
    // selects them by the same projected-error rule (distance to the block's bounding sphere). .btr borders are locked
    // (meshopt_SimplifyLockBorder): neighbouring blocks share their edge vertices, so seams stay crack-free.
    // Block levels are gentler than the statics' {0.5, 0.2}: a LOD block is already coarse, and at 50 % its error is
    // 5-12 px at the distances where it is drawn (never selected at 2 px); 80 % / 60 % are selected (T-D1 sweep:
    // {0.7, 0.45} and {0.85, 0.7} saved fewer triangles at the riverwood_approach peak).
    // T-CHARS2 [v1.8]: skin subsurface + specular texture (OSK_MAT_SUBSURFACE) and eye env maps (OSK_SHADER_EYE)
    // (--no-subsurface: pre-v1.8 output)
    bool skin_subsurface = true;
    bool layer_parallax = false; // C6 [v1.11]: multi-layer parallax materials (--layer-parallax; opt-in like the engine
                                 // side, gfx_mlp_on: +6 ms GPU in Alftand; scripts/build_mlp_fix.sh)
    bool matanim = true;  // T-FXANIM [v1.7]: write material animation tracks (--no-matanim: rest state only, pre-v1.7 output)
    bool quivers = false;   // every arrow of a quiver a submesh of its own (OSK_SUBMESH_ARROW)
    // A plant once it is picked (TESV.exe 0x455bd0): a switch of two shows the second (stems of mushrooms, a nest without
    // eggs); a model without one has its alpha test go from 128 to 160, which its blossoms' alpha in the texture lies between
    // (iFloraFullAlpha, iFloraEmptyAlpha). MeshStats::picked = shapes or switches it changed.
    bool picked = false;
    u32 stack = 0;          // so many arrows lie there (OSK_STACK_KEY), 0 = the model as it is
    bool balls = false;     // shapes on the loose balls of an explosion become submeshes of their own (OSK_BILLBOARD_BALL)
    bool sun_split = false; // triangles the model's own walls and roof keep out of the sun become submeshes of their own
    bool lod_blocks = false;
    bool lod_cell_ranges = true; // v1.9: L4 .bto centroid cells, independent of simplified levels
    f32 lod_block_ratio[2] = {0.8f, 0.6f};
    f32 lod_block_min_gain = 0.05f;
    f32 lod_min_gain = 0.15f;            // a level must remove at least this fraction of the previous level
    f32 lod_normal_weight = 0.1f;        // vertex normals + colours (baked AO) in the simplification metric: an
                                         // attribute change of d counts as d * weight * extent of error, so shading
                                         // changes are bounded by the same projected-pixel threshold as geometry
                                         // (0 = geometry only; --lod-normal-weight)
};

struct MeshStats {
    u32 picked = 0;
    u32 geoms = 0, submeshes = 0, materials = 0, vertices = 0, indices = 0, vertex_format = 0;
    u32 billboard_submeshes = 0;  // [v1.10] submeshes with a camera-facing frame
    u32 src_vertices = 0, src_triangles = 0;
    u32 degenerate_dropped = 0;   // degenerate triangles removed (strips/lists)
    u32 zero_area_tris = 0;       // non-degenerate-index triangles with ~0 area (kept)
    u32 index_errors = 0;         // indices >= submesh vertex_count (must be 0)
    u32 strips_geoms = 0;
    u32 uv_clamped = 0, nonfinite_fixed = 0;
    u32 uv_recentered = 0;        // submesh UV axes shifted by an integer (wrap addressing)
    double acmr_before_sum = 0, acmr_after_sum = 0;  // ACMR (32-entry FIFO) x triangles
    double acmr16_after_sum = 0;  // T-E6: ACMR (16-entry FIFO) x triangles after optimisation
    u32 weld_removed = 0;         // T-E6: byte-identical vertices merged
    u32 lod_cell_bytes = 0;       // v1.9: cell-table bytes (alignment excluded), 0 = absent
    u32 lod_levels = 0;           // T-E6 [v1.5]: LOD levels written
    u32 lod_tris[2] = {0, 0};     // triangles per LOD level
    f32 lod_error[2] = {0, 0};    // object-space error per level (units)
    u32 skinned_skipped = 0, collision_objects = 0, hidden_skipped = 0, particle_skipped = 0, root_xf_dropped = 0;
    f32 uv_min[2] = {0, 0}, uv_max[2] = {0, 0};
    f32 uv_half_max_err = 0;      // max |f16(uv) - uv|
    f32 quant_max_err = 0;        // max |dequant(p) - p| (units)
    f32 quant_step[3] = {0, 0, 0};
    f32 src_min[3] = {0, 0, 0}, src_max[3] = {0, 0, 0};
    f32 out_min[3] = {0, 0, 0}, out_max[3] = {0, 0, 0};
    f32 bounds_err = 0;           // max |out bounds - src bounds|
    // tangent validation: mean dot of computed dP/du against NIF "Tangents"/"Bitangents" arrays
    u32 tangent_compared = 0;
    double dot_tan_sum = 0, dot_bitan_sum = 0;
    u32 tangents_from_source = 0, tangents_computed = 0;
    u32 model_space_normals = 0;
    u32 facegen_materials = 0;   // [v1.6] OSK_SHADER_FACEGEN (FaceGen head with a tint texture)
    u32 subsurface_materials = 0; // [v1.8] OSK_MAT_SUBSURFACE (skin subsurface / specular texture)
    u32 eye_materials = 0;        // [v1.8] OSK_SHADER_EYE
    u32 layer_parallax_materials = 0;  // [v1.11] OSK_MAT_LAYER_PARALLAX
    u32 lod_normal_maps_dropped = 0;
    u32 lod_normal_maps_kept = 0;
    u32 skipped_editor_markers = 0, skipped_emitter_meshes = 0, skipped_no_shader = 0;  // shapes dropped (never drawn in game)
    u32 refraction_materials = 0;     // OSK_MAT_REFRACTION
    u32 animated_shapes = 0;          // shapes in OSK_SUBMESH_ANIMATED submeshes
    u32 billboard_shapes = 0;
    u32 skinned_baked = 0;            // skinned shapes baked to static (convert_nif)
    f32 skinned_pose_max_offset = 0;  // max |posed - shape-space| of baked vertices (0 = bind pose)
    MatAnimStats matanim;             // T-FXANIM [v1.7] shader controllers -> material animation tracks
    u32 matanim_materials = 0;        // materials with tracks (OskMatAnimMaterial entries written)
    std::map<std::string, u32> shader_blocks;
    std::map<std::string, u32> unhandled_blocks;
    std::map<std::string, u32> block_types;
    u32 sun_tris = 0;                 // triangles in OSK_SUBMESH_NO_SUN submeshes (--sun-split)
    u32 weapon_blood_shapes = 0;      // issue #4: OSK_SUBMESH_WEAPON_BLOOD shapes (the NIF's own Weapon_Blood ones)
    u32 weapon_blood_made = 0;        // issue #4: blade / head shells made for weapon models without one
    std::vector<std::string> warnings;
};

struct MeshResult {
    std::vector<u8> payload;
    std::set<std::string> textures;  // normalised texture paths referenced by materials
    std::vector<OskMaterial> materials;
    std::vector<u8> sub_scabbard;    // per submesh: 1 = made of a weapon's Scb* shapes
    MeshStats stats;
};

// Render classification of one NIF shape (E2 converter request 2). SKIP_* shapes are never drawn by Skyrim in
// game and are dropped by the converter (counted in MeshStats::skipped_*).
enum class ShapeClass {
    Render,
    SkipEditorMarker,  // under an "EditorMarker" node: Creation Kit-only preview geometry
    SkipEmitterMesh,   // source shape of a NiPSysMeshEmitter (particles spawn on it; never drawn itself)
    SkipNoShader,      // no BS*ShaderProperty: Skyrim's renderer never draws it (waterfall/rapids "CurrentPlane" havok
                       // helpers, ...). Exception: in .btr/.bto LOD files these are the flat LOD water planes (lod=true).
};
ShapeClass classify_shape(const NifGeom &g, bool lod = false);
const char *shape_class_name(ShapeClass c);

bool is_lod_mesh_path(const std::string &norm_path);
// [v1.8] derived skin texture path "<sk>|<s>" (mesh.h "[v1.8] skin subsurface / specular"); is_subspec_path tells
// osk-tex to build it instead of reading a DDS.
inline std::string subspec_path(const std::string &sk, const std::string &s) { return sk + "|" + s; }
// "<dir>/<name>_sk.dds" -> "<dir>/<name>_s.dds" (the TXST pairing of vanilla skin maps); "" otherwise.
inline std::string subspec_sibling_s(const std::string &sk) {
    const std::string suf = "_sk.dds";
    if (sk.size() <= suf.size() || sk.compare(sk.size() - suf.size(), suf.size(), suf) != 0) return "";
    return sk.substr(0, sk.size() - suf.size()) + "_s.dds";
}
inline bool is_subspec_path(const std::string &p) { return p.find('|') != std::string::npos; }
OskMaterial build_material(const NifMaterial &m, bool has_colors, bool lod, const MeshOptions &o,
                           std::vector<std::string> &tex_paths, MeshStats &st);
bool convert_nif(const u8 *data, size_t size, const std::string &norm_path, const MeshOptions &opt, MeshResult &out,
                 std::string &err);
// A skinned shape as plain geometry, as its bones (node_pose) or as the shape itself has it.
f32 bake_skin(NifGeom &g, bool node_pose);
// Puts a variant's textures on the model's shapes.
void apply_variant(NifFile &nif, const oskv::Variant &v);
// Converts already-parsed geometry.
bool build_mesh(const NifFile &nif, const std::string &norm_path, const MeshOptions &opt, MeshResult &out,
                std::string &err);

// When set, every texture path of every mesh built from now on is also put here (single-threaded tools).
extern std::set<std::string> *g_mesh_textures;

// Validates an OSKM payload (structure, index ranges). Returns empty string when valid.
std::string validate_oskm(const u8 *p, size_t n);

}  // namespace oska
