// NIF reader for Skyrim LE static geometry (20.2.0.7, user 12, bsver 83; also tolerates FO3-era 34).
// Parses the header (block types + block size table, so unknown blocks are skipped safely), walks the
// scene graph from the roots, bakes node transforms into object space and returns flat geometry
// pieces with their material description.
#pragma once

#include <osk/types.h>

#include <array>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace oska {

// One shader-property controller (T-FXANIM): BSEffectShaderPropertyFloatController / ...ColorController,
// BSLightingShaderPropertyFloatController / ...ColorController on the shader property, or
// BSNiAlphaPropertyTestRefController on the NiAlphaProperty. Layouts from nif.xml (20.2.0.7):
//   NiTimeController: next ref, flags u16, frequency, phase, start time, stop time, target ptr (26 B)
//   NiSingleInterpController: + interpolator ref; BS*ShaderProperty*Controller: + controlled variable/colour u32
//   NiFloatInterpolator: value f32, data ref -> NiFloatData; NiPoint3Interpolator: value f32[3], data ref -> NiPosData
//   NiFloatData / NiPosData KeyGroup: num keys u32, [key type u32], keys (time, value[, fwd, bwd] | [, t, b, c])
struct NifShaderAnim {
    enum Source : u8 { EFFECT_FLOAT, EFFECT_COLOR, LIGHTING_FLOAT, LIGHTING_COLOR, ALPHA_TEST_REF };
    Source source = EFFECT_FLOAT;
    std::string ctlr_type;    // block type name
    u32 variable = 0;         // EffectShaderControlledVariable / LightingShaderControlledVariable / ...Color
    u16 flags = 0;            // NiTimeController flags: bit 0 app-init, bits 1-2 cycle type, bit 3 active
    f32 frequency = 1, phase = 0, start = 0, stop = 0;
    u32 ncomp = 1;            // 1 (float) or 3 (colour)
    f32 value[3] = {0, 0, 0}; // interpolator pose value (used when there are no keys)
    u32 key_type = 0;         // 1 linear, 2 quadratic, 3 TBC, 5 constant (0 = no keys)
    // keys: per key time then value[ncomp], then (quadratic) fwd[ncomp] bwd[ncomp] or (TBC) t, b, c
    std::vector<f32> keys;
    u32 key_count = 0;
    std::string interp_type;  // interpolator block type ("" = none)
    std::string sequence;     // manager-controlled (NiBlend*Interpolator): the NiControllerSequence that supplied the
                              // interpolator and the timing (cycle / frequency / start / stop); "" = own interpolator
    u32 cycle() const { return (flags >> 1) & 3u; }  // 0 loop, 1 reverse (ping-pong), 2 clamp
    bool active() const { return (flags & 8u) != 0; }
    u32 key_floats() const { return 1 + ncomp * (key_type == 2 ? 3 : 1) + (key_type == 3 ? 3 : 0); }
};

struct NifMaterial {
    enum Kind { NONE, LIGHTING, EFFECT, OTHER } kind = NONE;
    std::string shader_block;  // block type name of the shader property
    u32 shader_type = 0;       // BSLightingShaderProperty skyrim shader type
    u32 flags1 = 0, flags2 = 0;
    f32 uv_offset[2] = {0, 0}, uv_scale[2] = {1, 1};
    u32 clamp_mode = 3;        // TexClampMode: 0 clamp/clamp, 1 clamp/wrap, 2 wrap/clamp, 3 wrap/wrap
    std::string textures[9];   // texture set slots (raw strings as stored)
    f32 emissive[3] = {0, 0, 0};
    f32 emissive_mult = 1;
    f32 alpha = 1;
    f32 glossiness = 80;
    f32 specular[3] = {1, 1, 1};
    f32 specular_strength = 1;
    f32 env_scale = 1;
    f32 refraction_strength = 0;
    f32 lighting_effect[2] = {0, 0};  // BSLightingShaderProperty LightingEffect1 (soft light wrap), 2 (rim power)
    // Shader-type specific trailing fields (nif.xml BSLightingShaderProperty, Skyrim BSVER 83):
    //   1 env map: env_scale; 5 skin tint: tint_color; 6 hair tint: tint_color; 7 parallax occ: parallax[0..1] =
    //   max passes, scale; 11 multi-layer parallax: parallax[0..3] = inner thickness, refraction scale, inner uv
    //   scale u, v + env_scale = env map strength; 14 sparkle snow: sparkle[4]; 16 eye env: env_scale = eye cubemap
    //   scale, eye_center[0..2] left / [3..5] right reflection centre.
    bool has_tint = false;              // type 5 / 6: tint_color read
    f32 tint_color[3] = {1, 1, 1};
    f32 parallax[4] = {0, 0, 0, 0};
    f32 sparkle[4] = {0, 0, 0, 0};
    f32 eye_center[6] = {0, 0, 0, 0, 0, 0};
    bool has_controller = false;      // the shader property has a controller (animated UV/colour/alpha)
    std::vector<NifShaderAnim> anims; // T-FXANIM: parsed shader / alpha-test-ref controllers (chain order)
    u32 anim_unparsed = 0;            // controllers in the chain that are not shader float/colour controllers
    // effect shader
    std::string effect_source, effect_greyscale;
    f32 effect_emissive[4] = {1, 1, 1, 1};
    u8 effect_lighting_influence = 0;  // 0..255
    u8 effect_env_min_lod = 0;
    f32 effect_falloff[4] = {1, 1, 1, 1};  // start angle, stop angle, start opacity, stop opacity (raw: cosines)
    f32 effect_soft_depth = 0;             // soft falloff depth (units)
    // sky shader (BSSkyShaderProperty)
    std::string sky_source;
    u32 sky_object_type = 0;  // 0 texture, 1 sunglare, 2 sky, 3 clouds, 5 stars, 7 moon/stars mask
    // NiAlphaProperty
    bool has_alpha_prop = false;
    u16 alpha_flags = 0;
    u8 alpha_threshold = 0;
};

// Skinning data of one geometry (NiSkinInstance / BSDismemberSkinInstance + NiSkinData + NiSkinPartition).
// Transforms are row-major 3x4 acting on column vectors (p' = M*p), like everything else in this reader.
struct NifSkinPartition {
    std::vector<u16> bones;     // palette: indices into NifSkin::bone_names
    std::vector<u16> vmap;      // partition vertex -> geometry vertex
    std::vector<f32> weights;   // [vmap.size() * weights_per_vertex]
    std::vector<u8> bone_idx;   // [vmap.size() * weights_per_vertex], index into `bones`
    u32 weights_per_vertex = 0;
    std::vector<u32> tris;      // triangle list in PARTITION vertex numbering (strips expanded)
    u32 degenerate = 0;
    u16 body_part = 0xFFFF;     // BSDismemberSkinInstance body part (SBP_* id), 0xFFFF = none
    u16 part_flags = 0;
};

struct NifSkin {
    std::string instance_type;              // NiSkinInstance / BSDismemberSkinInstance
    std::string skeleton_root;              // name of the skeleton root node
    std::vector<std::string> bone_names;    // exact node names (osk_fnv1a64 of these = bone name hash)
    std::vector<s32> bone_blocks;
    std::vector<std::array<f32, 12>> skin_to_bone;  // NiSkinData per-bone transform
    std::vector<std::array<f32, 12>> bone_world;    // bind-pose world of the bone node in this NIF (if visited)
    std::vector<u8> bone_world_valid;
    f32 overall[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};  // NiSkinData overall skin transform
    f32 shape_world[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};  // transform baked into NifGeom::pos
    // NiSkinData per-vertex influences (bone, weight) when present (has_vertex_weights)
    std::vector<std::vector<std::pair<u16, f32>>> vertex_weights;  // per geometry vertex
    std::vector<NifSkinPartition> parts;
};

struct NifGeom {
    std::string name;
    std::string block_type;      // NiTriShape / NiTriStrips / BSLODTriShape ...
    u32 block_index = 0;
    std::vector<f32> pos;        // xyz, object space (transforms baked)
    std::vector<f32> nrm;        // xyz or empty
    std::vector<f32> tan;        // xyz (dP/du) from source data or empty
    std::vector<f32> bitan;      // xyz (dP/dv) from source data or empty
    std::vector<f32> uv;         // uv or empty
    std::vector<f32> col;        // rgba or empty
    std::vector<u32> tris;       // triangle list (degenerates removed)
    f32 bound[4] = {0, 0, 0, 0}; // the file's bounding sphere (xyz, radius), object space
    u32 degenerate_dropped = 0;  // from strips/lists
    bool from_strips = false;
    bool tangent_from_extra = false;
    bool has_controller = false;     // the shape itself has a self-animating controller (morph, transform, vis)
    bool parent_animated = false;    // an ancestor has one (or is a NiBSAnimationNode); sequence managers
                                     // (NiControllerManager / NiMultiTargetTransformController) do not count
    bool editor_marker = false;      // the shape or an ancestor is named "EditorMarker*" (CK-only geometry)
    bool scabbard = false;           // the shape or an ancestor is the weapon's "Scb" node (see nif.cpp)
    bool emitter_mesh = false;       // referenced by a NiPSysMeshEmitter (emitter source shape)
    bool under_particle_node = false; // ancestor is NiBSParticleNode / BSMasterParticleSystem
    bool billboard = false;          // ancestor is NiBillboardNode
    f32 billboard_xf[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};  // that node -> object space
    u16 billboard_mode = 0;          // its nif.xml BillboardMode (0 always face camera, 1 rotate about up, ...)
    s32 billboard_node = -1;         // its block index
    std::string parent_name;         // direct parent node name
    std::string moving;              // the topmost (moving_nearest: nearest) of NifParseOptions::moving it hangs on, or is ("" = none)
    NifMaterial mat;
    bool skinned = false;
    NifSkin skin;  // valid when skinned
};

// T-PARTICLES: one NiParticleSystem / BSStripParticleSystem with its emitter, modifiers and emitter controller
// (nif.xml 20.2.0.7, BSVER 83; parsed only with NifParseOptions::particles). Transforms are object space (NIF root),
// row-major 3x4 like NifGeom::pos. Pointers to scene nodes (emitter / gravity objects) are resolved after the walk.
struct NifParticleSystem {
    std::string name, block_type;
    u32 block = 0;
    f32 world[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};  // particle system node -> root
    bool world_space = true;
    bool animated = false;        // an ancestor has a self-animating controller (moving emitters: stored at rest)
    NifMaterial mat;              // BSEffectShaderProperty + NiAlphaProperty of the system
    bool has_shader = false;
    u16 max_particles = 0;        // NiPSysData BS Max Vertices
    std::vector<std::array<f32, 4>> subtex;  // NiPSysData sub-texture offsets (u0 v0 u1 v1)
    // emitter (the first NiPSys*Emitter modifier)
    std::string emitter_type;     // "" = none
    f32 speed = 0, speed_var = 0, decl = 0, decl_var = 0, planar = 0, planar_var = 0;
    f32 init_color[4] = {1, 1, 1, 1};
    f32 radius = 1, radius_var = 0, life = 1, life_var = 0;
    f32 emitter_world[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};  // emitter object -> root
    bool emitter_world_valid = false;
    f32 dims[3] = {0, 0, 0};      // box w h d / sphere r / cylinder r h
    std::vector<f32> mesh_points; // NiPSysMeshEmitter: sample points (xyz) in root space
    std::vector<f32> mesh_normals; // one per point
    u32 mesh_velocity_type = 0, mesh_emit_from = 0;
    f32 mesh_axis[3] = {1, 0, 0};
    // emitter controller (birth rate keys, visibility keys)
    bool has_birth = false;
    NifShaderAnim birth;          // ncomp 1: NiFloatInterpolator value / NiFloatData keys (particles per second)
    std::vector<std::pair<f32, u8>> vis_keys;  // NiBoolData (time, on)
    u8 vis_value = 1;             // NiBoolInterpolator value when there are no keys (2 = invalid)
    // modifiers
    bool simple_color = false;
    f32 fade_in = 0, fade_out = 1, color_t[4] = {0, 0, 0, 1};
    f32 colors[3][4] = {{1, 1, 1, 1}, {1, 1, 1, 1}, {1, 1, 1, 1}};
    std::vector<f32> scales;      // BSPSysScaleModifier
    bool rotation = false, rot_random_sign = false;
    f32 rot_speed = 0, rot_speed_var = 0, rot_angle = 0, rot_angle_var = 0;
    struct Gravity {
        f32 axis[3] = {0, 0, 1};  // root space unless world_aligned
        f32 pos[3] = {0, 0, 0};   // gravity object origin, root space
        f32 decay = 0, strength = 0, turbulence = 0, turbulence_scale = 1;
        u32 force = 0;            // 0 planar, 1 spherical
        bool world_aligned = false, active = true;
    };
    std::vector<Gravity> gravity;
    bool drag = false;
    f32 drag_pct = 0, drag_range = 0, drag_falloff = 0;
    bool subtex_mod = false;
    f32 subtex_params[7] = {0, 0, 0, 0, 0, 0, 0};  // start, start fudge, end, loop start, loop fudge, count, count fudge
    bool lod = false;
    f32 lod_params[4] = {0, 0, 0, 1};
    std::vector<std::string> modifiers;   // every modifier type in order (report)
    std::vector<std::string> unhandled;   // modifier / controller types not converted
    std::vector<std::string> warnings;
};

// BSValueNode (add-on node attachment point): name "AddOnNode<n>", Value n -> ADDN record with DATA n.
struct NifValueNode {
    std::string name;
    u32 value = 0;
    u8 flags = 0;
    f32 world[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
};

struct NifStats {
    std::map<std::string, u32> block_types;  // every block type seen (count)
    std::map<std::string, u32> unhandled;    // block types the walker met in the graph but does not convert
    u32 skinned_skipped = 0;
    u32 collision_objects = 0;
    u32 hidden_skipped = 0;
    u32 root_xf_dropped = 0;         // root nodes whose own (non-identity) transform was not applied (opt.ref_root)
    u32 particle_skipped = 0;
    u32 geom_no_data = 0;
    u32 editor_markers = 0;          // shapes under EditorMarker nodes (flagged, see NifGeom::editor_marker)
    u32 emitter_meshes = 0;          // shapes referenced by NiPSysMeshEmitter
    u32 size_mismatch = 0;       // parsed blocks whose consumed size != block size table entry
    std::vector<std::string> size_mismatch_types;
};

// Raw block table, kept so other passes (collision) can read blocks the geometry walker ignores.
struct NifBlockTable {
    std::vector<std::string> type_names;
    std::vector<u16> type_of;
    std::vector<size_t> offs;
    std::vector<u32> sizes;
    std::vector<std::string> strings;
    std::vector<s32> roots;
    bool valid(s32 b) const { return b >= 0 && (size_t)b < type_of.size(); }
    const std::string &type(s32 b) const { return type_names[type_of[(size_t)b]]; }
};

// A NiCollisionObject met on a node or geometry of the scene graph, with the owner's object-space
// transform (same convention and root handling as the baked render geometry).
struct NifCollisionRef {
    s32 block = -1;              // bhkCollisionObject / bhkBlendCollisionObject / bhkSPCollisionObject ...
    s32 owner = -1;              // owning node block
    std::string owner_name;
    f32 world[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    bool hidden = false;         // owner (or an ancestor) has the hidden flag
    std::string moving;          // as NifGeom::moving
};

struct NifParseOptions {
    bool skinned = false;    // parse skinned geometry (NifGeom::skinned) instead of skipping it
    bool collision = false;  // record NifFile::collisions (also under hidden nodes, flagged)
    bool node_worlds = false; // fill NifFile::node_world_by_name (skeleton NIFs)
    bool ref_root = true;     // T-ROOTXF: model placed by a reference: Skyrim replaces the root node's local transform with the
                              // reference's, so the NIF's own one (e.g. wrbreezebase.nif, -90 deg about Z) is never applied
    const std::map<std::string, std::array<f32, 12>> *node_local = nullptr; // nodes that stand elsewhere than in the file (3x4, row-major, in the parent)
    const std::map<std::string, bool> *shown = nullptr; // nodes and shapes an animation shows (true) or hides, whatever their own flag says
    const std::set<std::string> *moving = nullptr; // nodes a sequence moves: NifGeom::moving, NifFile::moving
    bool moving_nearest = false; // NifGeom::moving / NifFile::moving: the nearest of `moving` above, not the topmost (parts
                                 // that move on parts that move: a bear trap's hinges on its jaws)
    bool particles = false;   // T-PARTICLES: fill NifFile::psys / value_nodes (also keeps emitter-mesh shapes)
    std::vector<std::string> sequences; // the sequences a placed model rests in (behavior_rest.h): its controllers take
                                        // their curves from these alone; none, or none of the file's = the best guess by name
};

struct NifFile {
    u32 version = 0, user_version = 0, bs_version = 0;
    std::vector<NifGeom> geoms;
    NifStats stats;
    NifBlockTable blocks;
    std::vector<NifCollisionRef> collisions;
    std::map<std::string, std::array<f32, 12>> node_world_by_name;  // first node of each name (opt.node_worlds)
    std::map<std::string, std::string> node_parent_by_name;          // T-CHARS4: its parent node's name ("" = root)
    struct Moving { std::array<f32, 12> parent, local; }; // its parent in object space, itself in the parent
    std::map<std::string, Moving> moving;    // opt.moving: the topmost ones (opt.moving_nearest: every one met)
    std::map<std::string, std::array<f32, 12>> node_local; // where each node stands in its parent
    std::vector<NifParticleSystem> psys;     // T-PARTICLES (opt.particles)
    std::vector<NifValueNode> value_nodes;   // T-PARTICLES (opt.particles): BSValueNode add-on points
};

bool nif_parse(const u8 *data, size_t size, NifFile &out, std::string &err);
bool nif_parse(const u8 *data, size_t size, const NifParseOptions &opt, NifFile &out, std::string &err);

// Skyrim shader flag bits used by the converter.
enum : u32 {
    SLSF1_SPECULAR = 1u << 0,
    SLSF1_SKINNED = 1u << 1,
    SLSF1_TEMP_REFRACTION = 1u << 2,
    SLSF1_VERTEX_ALPHA = 1u << 3,
    SLSF1_GREYSCALE_TO_PALETTE_COLOR = 1u << 4,
    SLSF1_GREYSCALE_TO_PALETTE_ALPHA = 1u << 5,
    SLSF1_USE_FALLOFF = 1u << 6,
    SLSF1_ENVMAP = 1u << 7,
    SLSF1_MODEL_SPACE_NORMALS = 1u << 12,
    SLSF1_LANDSCAPE = 1u << 14,
    SLSF1_REFRACTION = 1u << 15,
    SLSF1_FIRE_REFRACTION = 1u << 16,
    SLSF1_EYE_ENVMAP = 1u << 17,
    SLSF1_OWN_EMIT = 1u << 22,
    SLSF1_DECAL = 1u << 26,
    SLSF1_DYNAMIC_DECAL = 1u << 27,
    SLSF1_SOFT_EFFECT = 1u << 30,
    SLSF2_ZBUFFER_WRITE = 1u << 0,
    SLSF2_LOD_LANDSCAPE = 1u << 1,
    SLSF2_LOD_OBJECTS = 1u << 2,
    SLSF2_DOUBLE_SIDED = 1u << 4,
    SLSF2_VERTEX_COLORS = 1u << 5,
    SLSF2_GLOW_MAP = 1u << 6,
    SLSF2_BILLBOARD = 1u << 13,
    SLSF2_WEAPON_BLOOD = 1u << 17,  // issue #4: shown only while the weapon is bloody (osk/mesh.h OSK_SUBMESH_WEAPON_BLOOD)
    SLSF2_CLOUD_LOD = 1u << 20,
    SLSF2_MULTI_LAYER_PARALLAX = 1u << 24,  // C6: set on every type-11 shape of Skyrim.esm's meshes (501 shapes)
    SLSF2_SOFT_LIGHTING = 1u << 25,
    SLSF2_RIM_LIGHTING = 1u << 26,
    SLSF2_BACK_LIGHTING = 1u << 27,
    SLSF2_TREE_ANIM = 1u << 29,
    SLSF2_EFFECT_LIGHTING = 1u << 30,
    SLSF2_HD_LOD_OBJECTS = 1u << 31,
};

}  // namespace oska
