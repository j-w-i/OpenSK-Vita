// The walkable regions on either side of every teleport door -> 'DNAV', 'RGNR', 'RGNP' rows (shared/include/osk/
// records_ai.h), for the route a quest marker shows (issue #21).
#pragma once

#include "esm_reader.h"

#include <osk/records_ai.h>

#include <map>
#include <string>
#include <utility>
#include <vector>

namespace osk {
namespace nav {

struct TeleportDoor {
    u32 form = 0, dest = 0;       // REFR, the door it leads to
    u32 world = 0, cell = 0;      // its space (world != 0: exterior)
    f32 pos[3] = {};
    f32 dest_pos[3] = {};         // where travellers appear
    u32 navm = 0, tri = 0;        // XNDP: the triangle in front of it (navm 0 = the record has none)
    bool automatic = false;       // its base takes whoever touches it (DOOR FNAM 0x02: AutoLoadDoor01)
    bool minimal = false;         // its base is for minimal use (DOOR FNAM 0x08)
};

// A locked door that is no teleport door, inside (a jail cell's gate): the navmesh under it parts its regions.
struct InnerDoor {
    u32 form = 0, cell = 0;
    f32 pos[3] = {};
};

struct RegionMap {
    std::vector<OskRecRegionPoint> points;
    u32 main = 0;
};

struct DoorRegions {
    std::vector<std::pair<u32, OskRecDoorNav>> doors;
    std::map<u32, std::vector<u32>> reach;  // region -> others one can get to
    std::map<u32, RegionMap> spaces;        // CELL / WRLD form -> map, spaces of several regions only
    std::string report;
};

void door_regions(const esm::LoadOrder &lo, const std::vector<TeleportDoor> &doors, DoorRegions &out,
                  const std::vector<InnerDoor> &locked = {});

}  // namespace nav
}  // namespace osk
