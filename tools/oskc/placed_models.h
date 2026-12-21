// What scripts and quests put into the world: the bases a script's properties name (PlaceAtMe takes nothing else), directly
// or through a form list, and what quest aliases create (ALCO) -> an OSKR table 'PLCM' (shared/include/osk/records_ext.h OskRecPlcm: the model of each that no other table
// has) and the models of all of them, for osk-mesh and osk-particles. Explosions, hazards and projectiles are only in the
// models: they have tables of their own.
#pragma once

#include "esm_reader.h"

#include <osk/types.h>

#include <set>
#include <string>
#include <vector>

namespace osk {

struct PlacedModels {
    std::vector<u8> table;        // the 'PLCM' payload
    u64 key = 0;                  // ... its key in a pak
    std::set<std::string> models; // "meshes/....nif"
    size_t bases = 0, bad_vmad = 0;
};
PlacedModels placed_models(const esm::LoadOrder &lo);

}  // namespace osk
