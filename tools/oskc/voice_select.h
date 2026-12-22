// Voice selection (H3): which dialogue voice files the game's people can speak, driven by the records v1.4 dialogue tables (DIAL/INFO/VTYP/STRD/CNDP/QCND) and the actor tables (ACHR/NPCA/NPC_/
// LVLN/LCTN) instead of voice-folder globs.
//
//   whole game   = (the default) every ACHR, every NPC_ a script, an alias or a levelled list may bring, every place. With
//                  locations given only the actors of a slice:
//   slice actors = ACHRs in the slice exterior regions (default: Riverwood grid x 3..6, y -13..-9 of Tamriel and all of
//                  WhiterunWorld) + ACHRs in interior cells that hold a unique/location-ref actor of the slice
//                  locations (default RiverwoodLocation, WhiterunLocation and their child locations) + those actors.
//   voice types  = the actor's resolved NPC_ (ACHR.npc, the LVLN pick the actor module also uses) -> NPCA.traits_npc
//                  -> NPC_ VTCK; LVLN bases and LVLN templates contribute every NPC_ they can produce.
//   lines        = every INFO with a voice stem whose speaker-static conditions (GetIsID, GetIsReference, GetIsSex,
//                  GetIsRace, GetIsVoiceType on the subject; INFO ANAM speaker; owning quest's dialogue conditions)
//                  are not definitely false for at least one slice actor of that voice type. Everything else is
//                  treated as "may pass" (conservative), so the result is a superset of what the runtime can pick.
//   paths        = sound/voice/<plugin>/<voice type edid>/<stem>_<response number>.fuz, exactly the runtime key recipe
//                  of osk_dialogue_voice_key (engine/dialogue/dialogue.c).
#pragma once

#include <osk/types.h>

#include <functional>
#include <string>
#include <vector>

namespace oskaud {

struct SliceRegion {
    u32 world;          // WRLD form id
    s32 x0, y0, x1, y1; // inclusive grid range; x0 > x1 = whole world
};

struct VoiceSelectConfig {
    std::string records;        // records.osk (DIAL/INFO/... and REFL/NPC_/LVLN/LCTN/EDHX)
    std::string actor_records;  // actor_records.osk (ACHR/NPCA); empty = look in records.osk only
    std::vector<std::string> locations; // empty = the whole game; else a slice around these LCTNs, plus the regions
    std::vector<SliceRegion> regions = {{0x0000003Cu, 3, -13, 6, -9}, {0x0001A26Fu, 1, 0, 0, 0}};
    std::function<bool(const std::string &)> exists; // is the file in the archives (empty = not checked)
};

struct VoiceSelectResult {
    std::vector<std::string> paths; // voice file paths (sorted, unique)
    std::vector<std::string> tags;  // per path: "<owning quest edid> <DIAL subtype fourcc>" (report breakdowns)
    std::string report;             // human-readable summary (actors, voice types, filters)
};

bool select_slice_voices(const VoiceSelectConfig &cfg, VoiceSelectResult &out, std::string *err);

}  // namespace oskaud
