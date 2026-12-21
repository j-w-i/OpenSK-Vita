// What a placed model does while nobody uses it: the NiControllerSequence its behaviour graph rests in.
//
// A model with a BSBehaviorGraphExtraData (a forge, a smelter, blowing fog) names a Havok project; its behaviour's state
// machine starts in one state, and that state's BGSGamebryoSequenceGenerator names a sequence of the NIF. A forge starts in
// "Wait" (glowing coals, a few sparks); "Bellows", the first in the file, only plays while a smith works it. A start state
// that plays once and moves on at its "End" event (autoplay.hkx: AutoPlay -> AutoLoop) rests in the state that follows.
#pragma once

#include <osk/types.h>

#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace oska {

// One state machine whose states play sequences of the NIF. Event names are lower case; "end" is a sequence's own end.
struct BehaviorState {
    std::string sequence; // "" = none of the NIF's
    std::vector<std::pair<std::string, u32>> on; // event -> index into states
};
struct BehaviorMachine {
    u32 start = 0; // index into states
    std::vector<BehaviorState> states;
    std::vector<std::pair<std::string, u32>> any; // events every state hears
    u32 rest() const; // the state it settles in by itself
};

class BehaviorRest {
public:
    using ReadFile = std::function<bool(const std::string &path, std::vector<u8> &out)>;
    explicit BehaviorRest(ReadFile read) : read_(std::move(read)) {}
    // The sequences `nif` (at `path`, "meshes/...") rests in, one for each machine of its graph; none = no graph, a graph
    // without plain sequences, or a model that gameplay starts (spells, weapons, actors): the caller keeps its own rule.
    // Thread safe.
    std::vector<std::string> of(const std::string &path, const std::vector<u8> &nif);
    // The machines themselves (none for the same models).
    std::vector<BehaviorMachine> machines(const std::string &path, const std::vector<u8> &nif);

private:
    const std::vector<BehaviorMachine> &load(const std::string &project);
    ReadFile read_;
    std::mutex lock_;
    std::map<std::string, std::vector<BehaviorMachine>> done_;
};

// The machines of one behaviour file whose states play sequences.
std::vector<BehaviorMachine> behavior_machines(std::vector<u8> hkx);

}  // namespace oska
