// T-PARTICLES: NIF particle systems (NifParticleSystem, nif.h) -> OSPS emitters (osk/particles.h).
#pragma once

#include "nif.h"

#include <osk/mesh.h>
#include <osk/particles.h>

#include <array>
#include <map>
#include <string>
#include <vector>

namespace oska {

struct PsysEmitterOut {
    OskPsysEmitter e{};                       // material / point_first / uv_first are filled by the writer
    OskMaterial mat{};
    std::vector<f32> points;                  // xyz (mesh space), normal (OSK_PSYS_F_NORMALS)
    std::vector<std::array<u16, 4>> uvs;
    std::vector<std::string> textures;        // normalised texture paths of the material
    std::vector<std::string> notes;           // dropped features (report)
};

struct PsysBuildStats {
    u32 systems = 0, converted = 0;
    std::map<std::string, u32> skipped;        // reason -> count
    std::map<std::string, u32> unhandled;      // modifier / controller types not converted
    std::map<std::string, u32> emitters;       // emitter type -> count
    std::map<std::string, u32> modifiers;      // every modifier type seen on converted systems
    u32 birth_keyed = 0, vis_keyed = 0, burst = 0, subtex = 0, addon = 0;
    void add(const PsysBuildStats &o);
};

// Converts one particle system. `place` = extra transform (add-on node placement, identity otherwise) applied on top of
// the NIF's root space. Returns false (and the reason) when the system cannot be drawn (no emitter, no effect shader,
// never emits).
bool psys_convert(const NifParticleSystem &ps, const f32 place[12], bool addon, PsysEmitterOut &out, std::string &why,
                  PsysBuildStats &st);

// Whether two converted systems look the same.
bool psys_same(const PsysEmitterOut &a, const PsysEmitterOut &b);

// Human-readable one-line summary of an emitter (dump file).
std::string psys_describe(const OskPsysEmitter &e, const OskMaterial &m);

// Validates an OSPS payload; empty string when valid.
std::string validate_osps(const u8 *p, size_t n);

}  // namespace oska
