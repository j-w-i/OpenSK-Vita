// What the behaviour graphs of placed things do with the clips of their NIF -> 'PGRF' of doors.osk. Owner: lead.
#pragma once
#include "bsa.h"

#include <string>
#include <vector>

namespace oska {

struct PropGraphState {
    std::string clip, sound;                       // "SoundPlay.<SNDR>" or ""
    std::vector<std::string> beside;               // clips that run all the while, in a state around it
    bool start = false;
    std::vector<std::pair<std::string, u32>> to;   // event -> state, the first that has it
    f32 blend = 0;                                 // seconds in which one comes over into it from another
    std::vector<std::string> hello, bye;           // what else it says as it begins, and when it has gone (BSEventOnDeactivateModifier: at the end of the blend)
};
// `project`: the model's BSBehaviorGraphExtraData ("meshes/....hkx"). Machines inside a state are laid flat; of several that run
// side by side each has a start of its own. False: no clip of a NIF is played (`report` says when it could not be read).
bool prop_graph(const BsaSet &bsa, const std::string &project, std::vector<PropGraphState> &out, std::string &report);

// The same for a graph that plays Havok's clips (hkbClipGenerator, files of their own) on the model's nodes.
struct HavokState {
    struct Says { f32 at; bool from_end; std::string event; };
    std::string clip, sound;      // "meshes/....hkx"
    bool start = false, held = false, loops = false; // held: the clip stands at `at` (0..1 of it)
    f32 speed = 1, at = 0;        // speed < 0: from its end to its beginning
    f32 from = 0;                 // seconds into the clip where it begins
    std::vector<Says> says;       // on its way
    std::vector<std::pair<std::string, u32>> to;
    f32 blend = 0;                // these three as above
    std::vector<std::string> hello, bye;
};
struct HavokGraph {
    std::string rig;              // the skeleton's file
    std::vector<HavokState> state;
    int start() const;                              // -1: none
    int hears(const std::string &event) const;      // the state a script's word leads to, -1: none
    int settles(int state) const;                   // where it has come to when that clip is over
};
bool havok_graph(const BsaSet &bsa, const std::string &project, HavokGraph &out, std::string &report);

// The clips a model stands in until something happens to it, the graph's own first; empty: no graph, or one of an effect (those are
// drawn as they go, not as they wait).
// What is left of somebody (effects/ashpile*.nif, the DLC's as well): it comes up, a third of its size and not seen at all at
// first, and then stays as its "mLoop" has it. That is what its mesh is.
inline bool is_ash_pile(const std::string &model) {
    const size_t e = model.find("/effects/");
    return e != std::string::npos && model.find("ashpile", e) != std::string::npos;
}
std::vector<std::string> placed_clips(const BsaSet &bsa, const std::string &model, const std::vector<u8> &nif);

}  // namespace oska
