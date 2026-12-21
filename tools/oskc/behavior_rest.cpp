#include "behavior_rest.h"

#include "hkx.h"
#include "nif.h"

#include <cctype>
#include <cstring>

namespace oska {
namespace {

using oskanim::HkxPack;

std::string lower_path(std::string s) {
    for (char &c : s) c = c == '\\' ? '/' : (char)std::tolower((unsigned char)c);
    return s;
}
std::string dir_of(const std::string &p) {
    const size_t k = p.rfind('/');
    return k == std::string::npos ? std::string() : p.substr(0, k + 1);
}

// Every "....hkx" named in a project or character file (.hkt, the source file, ships as .hkx).
std::vector<std::string> hkx_names(const std::vector<u8> &d) {
    std::vector<std::string> r;
    for (size_t i = 0; i + 4 <= d.size(); i++) {
        if (d[i] != '.' || std::tolower(d[i + 1]) != 'h' || std::tolower(d[i + 2]) != 'k') continue;
        size_t b = i;
        while (b && d[b - 1] >= 32 && d[b - 1] < 127) b--;
        std::string s = lower_path(std::string((const char *)&d[b], i - b)) + ".hkx";
        if (s.size() > 4) r.push_back(std::move(s));
    }
    return r;
}

// Field offsets of the 32-bit hk_2010.2 classes (Skyrim LE).
struct Graph {
    enum { SM_START = 56, SM_STATES = 92, SM_ANY = 104, ST_TRANSITIONS = 48, ST_GENERATOR = 52, ST_ID = 60, GEN_SEQUENCE = 40,
           TR_SIZE = 60, TR_EVENT = 40, TR_TO = 44 };
    const HkxPack &pk;
    std::vector<std::string> events;
    explicit Graph(const HkxPack &p) : pk(p) {
        for (u32 o : pk.of_class("hkbBehaviorGraphStringData")) {
            u32 d = 0, n = 0;
            if (pk.array(o + 8, d, n))
                for (u32 i = 0; i < n; i++) events.push_back(lower_path(pk.str(d + i * 4)));
            break;
        }
    }
    bool is(u32 o, const char *cls) const { const char *c = o ? pk.class_of(o) : nullptr; return c && !std::strcmp(c, cls); }
    std::vector<std::pair<std::string, s32>> transitions(u32 at) const { // event, state id
        std::vector<std::pair<std::string, s32>> r;
        u32 d = 0, n = 0;
        const u32 tr = pk.ptr(at);
        if (tr && pk.array(tr + 8, d, n))
            for (u32 i = 0; i < n; i++) {
                const s32 e = pk.s32_at(d + i * TR_SIZE + TR_EVENT);
                if (e >= 0 && (size_t)e < events.size()) r.emplace_back(events[(size_t)e], pk.s32_at(d + i * TR_SIZE + TR_TO));
            }
        return r;
    }
    bool machine(u32 sm, BehaviorMachine &m) const { // false: none of its states plays a sequence
        u32 d = 0, n = 0;
        if (!pk.array(sm + SM_STATES, d, n) || !n || n > 256) return false;
        std::map<s32, u32> at;
        std::vector<u32> st;
        for (u32 i = 0; i < n; i++)
            if (const u32 s = pk.ptr(d + i * 4)) at[pk.s32_at(s + ST_ID)] = (u32)st.size(), st.push_back(s);
        auto links = [&](u32 off, std::vector<std::pair<std::string, u32>> &out) {
            for (const auto &t : transitions(off))
                if (const auto it = at.find(t.second); it != at.end()) out.emplace_back(t.first, it->second);
        };
        bool any = false;
        for (u32 s : st) {
            BehaviorState b;
            const u32 g = pk.ptr(s + ST_GENERATOR);
            if (is(g, "BGSGamebryoSequenceGenerator")) b.sequence = pk.str(g + GEN_SEQUENCE), any = true;
            links(s + ST_TRANSITIONS, b.on);
            m.states.push_back(std::move(b));
        }
        links(sm + SM_ANY, m.any);
        if (const auto it = at.find(pk.s32_at(sm + SM_START)); it != at.end()) m.start = it->second;
        return any;
    }
};

}  // namespace

std::vector<BehaviorMachine> behavior_machines(std::vector<u8> hkx) {
    HkxPack pk;
    std::string err;
    std::vector<BehaviorMachine> r;
    if (!pk.parse(std::move(hkx), &err) || pk.ptr_size() != 4) return r;
    const Graph g(pk);
    for (u32 o : pk.of_class("hkbStateMachine")) {
        BehaviorMachine m;
        if (g.machine(o, m)) r.push_back(std::move(m));
    }
    return r;
}

u32 BehaviorMachine::rest() const {
    u32 s = start;
    for (int hop = 0; hop < 8 && s < states.size(); hop++) {
        u32 next = s;
        for (const auto &t : states[s].on)
            if (next == s && t.first == "end") next = t.second;
        if (next == s) break;
        s = next;
    }
    return s;
}

const std::vector<BehaviorMachine> &BehaviorRest::load(const std::string &project) {
    std::lock_guard<std::mutex> hold(lock_);
    const auto it = done_.find(project);
    if (it != done_.end()) return it->second;
    std::vector<BehaviorMachine> &out = done_[project]; // (a map's entries stay where they are)
    std::vector<u8> p, c, b;
    const std::string root = dir_of(project);
    if (!read_(project, p)) return out;
    for (const std::string &cn : hkx_names(p)) {
        if (!read_(root + cn, c)) continue;
        for (const std::string &bn : hkx_names(c))
            if (bn.find("behaviors/") != std::string::npos && read_(root + bn, b)) {
                out = behavior_machines(std::move(b));
                return out;
            }
    }
    return out;
}

std::vector<BehaviorMachine> BehaviorRest::machines(const std::string &path, const std::vector<u8> &nif) {
    const std::string lp = lower_path(path);
    for (const char *played : {"meshes/magic/", "meshes/weapons/", "meshes/actors/", "meshes/interface/", "meshes/mps/"})
        if (lp.compare(0, std::strlen(played), played) == 0) return {};
    static const char tag[] = "BSBehaviorGraphExtraData";
    bool has = false;
    for (size_t i = 0; i + sizeof tag < nif.size() && i < 8192 && !has; i++) has = !std::memcmp(&nif[i], tag, sizeof tag - 1);
    if (!has) return {};
    NifFile f;
    std::string err;
    if (!nif_parse(nif.data(), nif.size(), f, err)) return {};
    const NifBlockTable &t = f.blocks;
    for (size_t i = 0; i < t.type_of.size(); i++) {
        if (t.type((s32)i) != tag || t.offs[i] + 8 > nif.size()) continue;
        u32 file = 0;
        std::memcpy(&file, nif.data() + t.offs[i] + 4, 4);
        if (file < t.strings.size()) return load("meshes/" + lower_path(t.strings[file]));
    }
    return {};
}

std::vector<std::string> BehaviorRest::of(const std::string &path, const std::vector<u8> &nif) {
    std::vector<std::string> r;
    for (const BehaviorMachine &m : machines(path, nif))
        if (const u32 s = m.rest(); s < m.states.size() && !m.states[s].sequence.empty()) r.push_back(m.states[s].sequence);
    return r;
}

}  // namespace oska
