// Soundscape table (OSSC, shared/include/osk/soundscape.h) from Skyrim records. Owner: H2.
#pragma once

#include <osk/soundscape.h>
#include "esm_reader.h"

#include <functional>
#include <string>
#include <vector>

namespace ossc {

struct Options {
    bool interiors = true;
    u32 footstep_set = 0x21486; // FSTArmorLightFootstepSet
    // Returns true if a music key exists (music.osk); nullptr = assume present.
    std::function<bool(u64)> music_exists;
};

struct Report {
    u32 music_types = 0, tracks = 0, tracks_missing = 0, tracks_unknown_cond = 0;
    u32 regions = 0, region_sounds = 0, weather_sounds = 0;
    u32 cells = 0, cells_with_music = 0, cells_music_location = 0, cells_music_world = 0, worlds = 0, worlds_with_music = 0, emitters = 0, emitters_by_type[4] = {};
    u32 footsteps = 0, footstep_materials_default = 0;
    std::string text; // human readable details
};

// Half-hour mask of a CTDA list (only GetCurrentTime evaluated). `unknown` is set when other functions occur.
u64 hour_mask_from_ctda(const std::vector<const osk::esm::Subrecord *> &ctda, bool *unknown);

// SkyrimHavokMaterial CRC -> MATT editor id ("MaterialStone"), nullptr if unknown.
const char *havok_material_name(u32 crc);
// All of them.
std::vector<std::pair<u32, std::string>> havok_materials();

std::vector<u8> build(const osk::esm::LoadOrder &lo, const Options &opt, Report *rep);

}  // namespace ossc
