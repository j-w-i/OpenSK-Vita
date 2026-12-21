// ESM worldspace -> OSKW (world index) + OSKC (cells) + OSKL (terrain) payloads. Owner: B2.
#pragma once

#include "esm_reader.h"

#include <osk/world.h>

#include <array>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace osk {
namespace world {

// Converter-local ref flag (stored in OskCellRef.flags, bits 9..15 are unused by world.h v1):
// sphere is a placeholder (no mesh bounds were available); refine with --mesh-pak.
// See "Interface change requests" in the B2 report.
// OSK_REFF_SPHERE_ESTIMATED now lives in shared/include/osk/world.h

struct Options {
    std::string world = "Tamriel";
    int min_x = 0, min_y = 0, max_x = 0, max_y = 0;   // inclusive grid bounds
    std::string mesh_pak;                              // optional meshes.osk for bounding spheres
    std::vector<std::string> archive_files;            // normalised file list of all BSAs (for LOD)
    int lod_margin[4] = {16, 32, 64, 1 << 20};         // cells around the region per level 4/8/16/32
    f32 placeholder_radius = 4096.f;                   // per unit scale, when mesh bounds are unknown
    std::string default_land_texture = "textures/landscape/dirt02.dds";
    bool euler_check = true;
    // [B6] reads a file from the archives (tree LOD .btt/.lst); empty = tree LOD blocks are not converted
    std::function<bool(const std::string &path, std::vector<u8> &out)> read_archive;
    bool tree_lod = true, water = true, grass = true;
    int tree_lod_margin = 16;          // cells around the region (L4 tree blocks)
    f32 grass_spacing = 64.f, grass_radius = 2048.f;  // recommended Vita expansion parameters (OskGrassHeader)
};

struct Payload {
    u64 key = 0;
    u16 type = 0;
    std::vector<u8> bytes;
    std::string name;
};

struct CellStats {
    int gx = 0, gy = 0;
    u32 form_id = 0;
    std::string editor_id, name;
    int refs = 0, rendered = 0, markers = 0, no_model = 0, unknown_base = 0, lights = 0, disabled = 0,
        persistent = 0, meshes = 0;
    bool terrain = false;
    f32 tz_min = 0, tz_max = 0, z_min = 0, z_max = 0, water = 0;
    int layers[4] = {}, dropped[4] = {};
};

struct Result {
    std::vector<Payload> payloads;
    std::set<std::string> meshes;      // normalised "meshes/..." paths needed by the region (+LOD)
    std::set<std::string> textures;    // normalised "textures/..." paths (terrain layers)
    std::vector<CellStats> cells;
    std::string report;                // human-readable validation report
    std::string refs_csv;              // per-ref traceability table
    u32 world_form_id = 0;
    int total_refs = 0, total_rendered = 0, total_persistent_reassigned = 0, lod_entries = 0;
    int tree_lod_blocks = 0, tree_lod_instances = 0, water_types = 0, grass_types = 0, grass_cells = 0, enable_parents = 0;
};

bool convert_world(const esm::LoadOrder &lo, const Options &opt, Result &out, std::string *err);

// T-WORLD: exterior worldspaces of a load order (winning, not deleted WRLD records).
struct WorldInfo {
    u32 form_id = 0, parent = 0;
    u16 use_parent = 0;              // PNAM flags (0x01 land, 0x02 LOD, ...)
    std::string edid, name;
    int cells = 0, refs = 0;         // exterior cells with a grid (XCLC), winning REFRs
    int min_x = 0, min_y = 0, max_x = -1, max_y = -1; // grid bounds of those cells (max < min: none)
};
std::vector<WorldInfo> list_worlds(const esm::LoadOrder &lo);

// Bounding spheres from a meshes.osk (OSKP of OSKM payloads).
class MeshPakBounds {
public:
    // `path` may list several paks, comma-separated, in mount order; each pak's dir/meshes_nonrender.txt is read
    bool open(const std::string &path, std::string *err = nullptr);
    bool loaded() const { return !spheres_.empty(); }
    bool sphere(u64 key, f32 out[4]) const;
    size_t size() const { return spheres_.size(); }
    // Meshes listed in <pak dir>/meshes_nonrender.txt (written by osk-mesh): every shape is editor-only
    // (EditorMarker / particle emitter source), so refs to them are treated as markers.
    bool nonrender(u64 key) const { return nonrender_.count(key) != 0; }
    size_t nonrender_count() const { return nonrender_.size(); }

private:
    std::map<u64, std::array<f32, 4>> spheres_;
    std::set<u64> nonrender_;
};

}  // namespace world
}  // namespace osk
