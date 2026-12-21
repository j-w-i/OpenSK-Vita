// Quest AI tables -> quest_ai.osk. See ai_records.h and shared/include/osk/records_ai.h. Owner: T-QUEST.
//
// PACK layout (Skyrim LE, verified on Skyrim.esm with a scratch dumper; same reading as xEdit):
//   EDID VMAD PKDT PSDT CTDA*(package conditions) [IDL*] [CNAM] QNAM PKCU{input count, template, version}
//   data input values: ANAM(type string) + CNAM|PLDT|PTDA|PDTO|TPIC ... in order, then UNAM(index) per value
//   XNAM marker
//   procedure tree (pre-order): ANAM(branch type) CITC(count) CTDA*count [PRCB{child count, flags}] [PNAM(procedure)]
//                               [FNAM flags] PKC2*(input index) [PFO2/PFOR]
//   data input names (templates): UNAM BNAM PNAM ...
//   POBA/POEA/POCA (on begin / end / change: INAM idle, SCHR, TNAM topic, PDTO)
// Instances carry no tree: the template chain (PKCU) provides it, and inputs missing in the instance fall back to the
// nearest template that has a value for that index.
#include "ai_records.h"
#include "door_regions.h"

#include "dialogue_records.h"
#include "world_math.h"

#include <map>
#include <osk/hash.h>
#include <osk/packages.h>
#include <osk/pak.h>
#include <osk/records_ai.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <deque>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace osk {
namespace ai {

using esm::Record;
using esm::RecordData;
using esm::Subrecord;
using esm::tag;

namespace {

void appendf(std::string &s, const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n > 0) s.append(buf, std::min<size_t>((size_t)n, sizeof buf - 1));
}
inline u32 rd32(const u8 *p) { u32 v; std::memcpy(&v, p, 4); return v; }
inline f32 rdf(const u8 *p) { f32 v; std::memcpy(&v, p, 4); return v; }
size_t align_up(size_t v, size_t a) { return (v + a - 1) & ~(a - 1); }
std::string zstr(const Subrecord &s) { return std::string((const char *)s.data, strnlen((const char *)s.data, s.size)); }
u64 rtab_key(u32 fourcc) { return osk_synth_key(OSK_ASSET_RECORDS, OSK_REC_KIND_TABLE, fourcc, 0); }

struct TableBuilder {
    u32 type, row_size;
    std::vector<std::pair<u32, std::vector<u8>>> rows;
    std::vector<u32> lists;
    TableBuilder(u32 t, u32 rs) : type(t), row_size(rs) {}
    OskRecList list(const std::vector<u32> &flat, u32 width) {
        OskRecList l{};
        if (flat.empty()) return l;
        l.count = (u32)(flat.size() / width);
        while (lists.size() % width) lists.push_back(0);
        l.first = (u32)(lists.size() / width);
        lists.insert(lists.end(), flat.begin(), flat.end());
        return l;
    }
    template <typename Row> void add(u32 key, const Row &r) {
        std::vector<u8> b(sizeof(Row));
        std::memcpy(b.data(), &r, sizeof(Row));
        rows.emplace_back(key, std::move(b));
    }
    world::Payload payload(const std::string &name) {
        std::stable_sort(rows.begin(), rows.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
        OskRecTableHeader h{};
        h.magic = OSK_RECORDS_MAGIC;
        h.version = OSK_RECORDS_VERSION;
        h.key_kind = OSK_REC_KEY_FORM_ID;
        h.rec_type = type;
        h.count = (u32)rows.size();
        h.row_size = row_size;
        size_t off = align_up(sizeof h, 16);
        h.keys_offset = (u32)off;
        off = align_up(off + rows.size() * 4, 16);
        h.rows_offset = (u32)off;
        off = align_up(off + rows.size() * row_size, 16);
        h.lists_offset = (u32)off;
        h.lists_count = (u32)lists.size();
        off = align_up(off + lists.size() * 4, 16);
        world::Payload p;
        p.key = rtab_key(type);
        p.type = OSK_ASSET_RECORDS;
        p.name = name;
        p.bytes.assign(off, 0);
        std::memcpy(p.bytes.data(), &h, sizeof h);
        for (size_t i = 0; i < rows.size(); i++) {
            std::memcpy(p.bytes.data() + h.keys_offset + i * 4, &rows[i].first, 4);
            std::memcpy(p.bytes.data() + h.rows_offset + i * row_size, rows[i].second.data(), row_size);
        }
        if (!lists.empty()) std::memcpy(p.bytes.data() + h.lists_offset, lists.data(), lists.size() * 4);
        return p;
    }
};

world::Payload pool_payload(u32 fourcc, const std::vector<u8> &bytes, u32 count, u32 row_size, const char *name) {
    OskRecTableHeader h{};
    h.magic = OSK_RECORDS_MAGIC;
    h.version = OSK_RECORDS_VERSION;
    h.key_kind = OSK_REC_KEY_FORM_ID;
    h.rec_type = fourcc;
    h.count = count;
    h.row_size = row_size;
    h.rows_offset = (u32)align_up(sizeof h, 16);
    world::Payload p;
    p.bytes.assign(align_up(h.rows_offset + bytes.size(), 16), 0);
    std::memcpy(p.bytes.data(), &h, sizeof h);
    if (!bytes.empty()) std::memcpy(p.bytes.data() + h.rows_offset, bytes.data(), bytes.size());
    p.key = rtab_key(fourcc);
    p.type = OSK_ASSET_RECORDS;
    p.name = name;
    return p;
}

int proc_of(const std::string &n) {
    static const struct { const char *name; int proc; } k[] = {
        {"Travel", OSK_AIPROC_TRAVEL}, {"Escort", OSK_AIPROC_ESCORT}, {"Follow", OSK_AIPROC_FOLLOW},
        {"FollowTo", OSK_AIPROC_FOLLOW_TO}, {"Patrol", OSK_AIPROC_PATROL}, {"Wander", OSK_AIPROC_WANDER},
        {"Sandbox", OSK_AIPROC_SANDBOX}, {"Sit", OSK_AIPROC_SIT}, {"Sleep", OSK_AIPROC_SLEEP}, {"Eat", OSK_AIPROC_EAT},
        {"UseIdleMarker", OSK_AIPROC_USE_IDLE_MARKER}, {"Activate", OSK_AIPROC_ACTIVATE},
        {"Acquire", OSK_AIPROC_ACQUIRE}, {"HoldPosition", OSK_AIPROC_HOLD_POSITION}, {"Wait", OSK_AIPROC_WAIT},
        {"Guard", OSK_AIPROC_GUARD}, {"ForceGreet", OSK_AIPROC_FORCE_GREET}, {"Say", OSK_AIPROC_SAY},
        {"UseWeapon", OSK_AIPROC_USE_WEAPON}, {"UseMagic", OSK_AIPROC_USE_MAGIC}, {"Shout", OSK_AIPROC_SHOUT},
        {"Flee", OSK_AIPROC_FLEE}, {"Find", OSK_AIPROC_FIND}, {"KeepAnEyeOn", OSK_AIPROC_KEEP_EYE_ON},
        {"LockDoors", OSK_AIPROC_LOCK_DOORS}, {"UnlockDoors", OSK_AIPROC_UNLOCK_DOORS}, {"Orbit", OSK_AIPROC_ORBIT},
        {"Hover", OSK_AIPROC_HOVER}, {"FlightGrab", OSK_AIPROC_FLIGHT_GRAB},
        {"DialogueActivate", OSK_AIPROC_DIALOGUE_ACTIVATE},
    };
    for (auto &e : k)
        if (strcasecmp(e.name, n.c_str()) == 0) return e.proc;
    return OSK_AIPROC_OTHER;
}
int branch_of(const std::string &n) {
    if (strcasecmp(n.c_str(), "Sequence") == 0) return OSK_AIBR_SEQUENCE;
    if (strcasecmp(n.c_str(), "Stacked") == 0) return OSK_AIBR_STACKED;
    if (strcasecmp(n.c_str(), "Simultaneous") == 0) return OSK_AIBR_SIMULTANEOUS;
    if (strcasecmp(n.c_str(), "Random") == 0) return OSK_AIBR_RANDOM;
    return -1;  // "Procedure"
}
int input_kind(const std::string &n) {
    static const struct { const char *name; int k; } k[] = {
        {"Bool", OSK_AIIN_BOOL}, {"Float", OSK_AIIN_FLOAT}, {"Int", OSK_AIIN_INT}, {"Location", OSK_AIIN_LOCATION},
        {"SingleRef", OSK_AIIN_SINGLE_REF}, {"TargetSelector", OSK_AIIN_TARGET_SELECTOR},
        {"ObjectList", OSK_AIIN_OBJECT_LIST}, {"Topic", OSK_AIIN_TOPIC}};
    for (auto &e : k)
        if (strcasecmp(e.name, n.c_str()) == 0) return e.k;
    return OSK_AIIN_NONE;
}

struct Branch {
    int type = -1;            // OSK_AIBR_* or -1 procedure
    int proc = 0;
    u32 fnam = 0;
    u32 children = 0;
    std::vector<OskRecCond> conds;
    std::vector<u8> inputs;   // PKC2
};

struct Pack {
    u32 form = 0;
    std::string edid;
    u32 pkdt_flags = 0;
    u8 type = 0, speed = 0;
    s8 month = -1, dow = -1, hour = -1, minute = 0;
    u8 date = 0;
    s32 duration = 0;
    u32 tmpl = 0, quest = 0;
    bool vmad_frag = false;
    std::vector<OskRecCond> conds;
    std::unordered_map<int, OskRecPkaiInput> values;  // UNAM index -> value
    std::unordered_map<int, std::string> names;       // input names (templates): UNAM index -> BNAM
    std::vector<Branch> tree;
};

struct RefInfo {
    bool ok = false;
    u32 base = 0, world = 0, cell = 0, flags = 0;
    f32 pos[3] = {0, 0, 0}, rot[3] = {0, 0, 0}, scale = 1.f;
    std::vector<std::pair<u32, u32>> linked;  // keyword, ref
};

}  // namespace

bool convert_ai(const esm::LoadOrder &lo, Result &R, std::string *err) {
    (void)err;
    std::string &rep = R.report;
    auto ref = [&](const Record &r, u32 local) -> u32 { return local ? lo.resolve(r.plugin, local) : 0; };
    RecordData d;
    std::vector<u8> cond_pool;  // OskRecCond bytes
    u32 ncond = 0;
    // T-QUEST8: CIS1 / CIS2 strings of the conditions (script variable names) -> 'AIST', offset | OSK_AI_STR
    std::vector<u8> str_pool(1, 0);
    std::map<std::string, u32> str_of;
    auto add_str = [&](std::vector<OskRecCond> &v, const Subrecord &s) {
        std::string t = zstr(s);
        if (v.empty() || t.empty()) return;
        auto it = str_of.find(t);
        if (it == str_of.end()) {
            it = str_of.emplace(t, (u32)str_pool.size()).first;
            str_pool.insert(str_pool.end(), t.begin(), t.end());
            str_pool.push_back(0);
        }
        v.back().str = it->second | OSK_AI_STR;
    };
    auto add_conds = [&](const std::vector<OskRecCond> &v) -> OskRecCondRef {
        OskRecCondRef c{ncond, (u32)v.size()};
        if (v.empty()) return OskRecCondRef{0, 0};
        size_t o = cond_pool.size();
        cond_pool.resize(o + v.size() * sizeof(OskRecCond));
        std::memcpy(cond_pool.data() + o, v.data(), v.size() * sizeof(OskRecCond));
        ncond += (u32)v.size();
        return c;
    };

    // ---- pass 1: records ----
    std::unordered_map<u32, Pack> packs;
    struct Npc { u32 tplt = 0; u16 tflags = 0; std::vector<u32> pkid; u32 dplt = 0; u32 race = 0; };
    std::unordered_set<u32> alias_refs;  // T-QUEST8: ALFR of every quest alias
    std::unordered_map<u32, f32> sm_hours;  // T-QUEST8: story manager, QUST -> hours until reset (the longest of its nodes)
    std::unordered_map<u32, std::vector<u32>> race_kw;  // T-QUEST8 (the last plugin's RACE wins)
    std::unordered_set<u32> horse_races;  // RACE whose EDID contains "Horse"
    std::unordered_map<u32, Npc> npcs;
    std::unordered_map<u32, std::vector<u32>> flst;
    std::unordered_set<u32> vmad_forms, furn_forms, door_bases, auto_doors, acti_forms;
    std::unordered_map<u32, f32> idlm_time;
    TableBuilder actv(OSK_FOURCC('A', 'C', 'T', 'V'), sizeof(OskRecActv));  // T-QUEST8
    TableBuilder dest(OSK_FOURCC('D', 'E', 'S', 'T'), sizeof(OskRecDest));  // T-QUEST8
    auto pool_str = [&](const std::string &t) -> u32 {
        if (t.empty()) return 0;
        auto it = str_of.find(t);
        if (it == str_of.end()) {
            it = str_of.emplace(t, (u32)str_pool.size()).first;
            str_pool.insert(str_pool.end(), t.begin(), t.end());
            str_pool.push_back(0);
        }
        return it->second;
    };
    TableBuilder qapk(OSK_FOURCC('Q', 'A', 'P', 'K'), sizeof(OskRecList));
    TableBuilder qafc(OSK_FOURCC('Q', 'A', 'F', 'C'), sizeof(OskRecList));
    TableBuilder smhr(OSK_FOURCC('S', 'M', 'H', 'R'), sizeof(f32));  // T-QUEST8: hours until the story manager starts a quest again
    TableBuilder rakw(OSK_FOURCC('R', 'A', 'K', 'W'), sizeof(OskRecList));  // T-QUEST8: the keywords of a race
    TableBuilder qafi(OSK_FOURCC('Q', 'A', 'F', 'I'), sizeof(OskRecList));  // T-QUEST8
    int alias_fc = 0, alias_fi = 0;
    TableBuilder scap(OSK_FOURCC('S', 'C', 'A', 'P'), sizeof(OskRecList));
    int alias_pk = 0, scene_pk = 0;
    std::vector<const Record *> refrs;
    // T-INTROVIS: IDLC = IDLE form -> clip key. The animation event name (ENAM) goes through the behaviour graph in the
    // game; the engine has no behaviour graphs, so the converter derives the clip from the event name: "Idle" prefix
    // dropped, lower case, meshes/actors/character/animations/<name>.hkx (IdleCartPrisonerAIdle ->
    // cartprisoneraidle.hkx, a file of Skyrim - Animations.bsa). The engine checks that the clip is in the mounted paks.
    TableBuilder idlc(OSK_FOURCC('I', 'D', 'L', 'C'), 8);
    for (const Record &r : lo.records()) {
        if (lo.winner(r.form_id) != &r || r.deleted()) continue;
        const u32 t = r.type;
        if (t == tag("REFR") || t == tag("ACHR")) { refrs.push_back(&r); continue; }
        bool want = t == tag("PACK") || t == tag("NPC_") || t == tag("FLST") || t == tag("QUST") || t == tag("SCEN") ||
                    t == tag("IDLM") || t == tag("FURN") || t == tag("ACTI") || t == tag("DOOR") || t == tag("CONT") ||
                    t == tag("STAT") || t == tag("MSTT") || t == tag("FLOR") || t == tag("TACT") || t == tag("MISC") ||
                    t == tag("LIGH") || t == tag("RACE") || t == tag("IDLE") || t == tag("SMQN");
        if (!want) continue;
        if (!lo.read(r, d)) continue;
        if (t == tag("IDLE")) {
            std::string ev = d.zstring(tag("ENAM"));
            if (ev.size() > 4 && (ev.compare(0, 4, "Idle") == 0 || ev.compare(0, 4, "idle") == 0)) {
                std::string path = "meshes/actors/character/animations/" + ev.substr(4) + ".hkx";
                u64 k = osk_path_key(path.c_str());
                u32 row[2] = {(u32)k, (u32)(k >> 32)};
                idlc.add(r.form_id, row);
            }
            continue;
        }
        if (d.find(tag("VMAD"))) vmad_forms.insert(r.form_id);
        if (t == tag("FURN")) furn_forms.insert(r.form_id);
        if (t == tag("ACTI")) acti_forms.insert(r.form_id);
        if (t == tag("FURN") || t == tag("ACTI") || t == tag("TACT")) {
            OskRecActv a{};
            a.kind = t;
            a.name = pool_str(lo.lstring(r, d, tag("FULL")));
            if (t == tag("ACTI")) a.verb = pool_str(lo.lstring(r, d, tag("RNAM")));
            if (t == tag("TACT"))
                if (const Subrecord *s = d.find(tag("VNAM")); s && s->size >= 4) a.voice = ref(r, rd32(s->data));
            /* an activator without a name shows no prompt in the game: only scripts and levers' parents use it */
            if (a.name || t == tag("TACT")) actv.add(r.form_id, a);
        }
        if (const Subrecord *s = t != tag("NPC_") ? d.find(tag("DEST")) : nullptr; s && s->size >= 8) {
            OskRecDest ds{};
            ds.health = (s32)rd32(s->data);
            for (const Subrecord &x : d.subs()) {
                if (x.type != tag("DSTD") || x.size < 8 || ds.n >= OSK_DEST_STAGES) continue;
                auto &st = ds.stage[ds.n++];
                st.pct = x.data[0], st.index = x.data[2] /* the model damage stage: what scripts are told */, st.flags = x.data[3], st.dps = (s32)rd32(x.data + 4);
            }
            if (ds.n && ds.health > 0) dest.add(r.form_id, ds);
        }
        if (t == tag("DOOR")) {
            door_bases.insert(r.form_id);
            // FNAM 0x02 automatic: it takes whoever touches it (AutoLoadDoor01, the end of a slide or a fall)
            if (const Subrecord *s = d.find(tag("FNAM")); s && s->size >= 1 && (s->data[0] & 0x02)) auto_doors.insert(r.form_id);
        }
        if (t == tag("IDLM")) {
            f32 tm = 0;
            if (const Subrecord *s = d.find(tag("IDLT")); s && s->size >= 4) tm = rdf(s->data);
            idlm_time[r.form_id] = tm;
        } else if (t == tag("PACK")) {
            Pack p;
            p.form = r.form_id;
            p.edid = d.zstring(tag("EDID"));
            int phase = 0;  // 0 package data, 1 tree, 2 input names, 3 begin/end/change blocks
            std::vector<OskRecPkaiInput> vals;
            std::vector<int> unam;
            Branch *cur = nullptr;
            u32 citc_left = 0;
            int name_idx = -1;
            for (const Subrecord &s : d.subs()) {
                const u32 st = s.type;
                if (st == tag("POBA") || st == tag("POEA") || st == tag("POCA")) { phase = 3; continue; }
                if (phase == 3) continue;
                if (phase == 2) {
                    if (st == tag("UNAM") && s.size >= 1) name_idx = (int)(s8)s.data[0];
                    else if (st == tag("BNAM") && name_idx >= 0) p.names[name_idx] = zstr(s);
                    continue;
                }
                if (st == tag("VMAD")) {
                    // fragments present when the VMAD has bytes after the scripts block (cheap check: "Fragment" text)
                    for (u32 i = 0; i + 8 <= s.size; i++)
                        if (std::memcmp(s.data + i, "Fragment", 8) == 0) { p.vmad_frag = true; break; }
                    continue;
                }
                if (phase == 0) {
                    if (st == tag("PKDT") && s.size >= 8) { p.pkdt_flags = rd32(s.data); p.type = s.data[4]; p.speed = s.data[6]; }
                    else if (st == tag("PSDT") && s.size >= 12) {
                        p.month = (s8)s.data[0]; p.dow = (s8)s.data[1]; p.date = s.data[2]; p.hour = (s8)s.data[3];
                        p.minute = (s8)s.data[4]; std::memcpy(&p.duration, s.data + 8, 4);
                    } else if (st == tag("CTDA")) {
                        OskRecCond c;
                        if (rec::ctda_to_cond(lo, r, s, c)) p.conds.push_back(c);
                    } else if (st == tag("CIS1") || st == tag("CIS2")) add_str(p.conds, s);
                    else if (st == tag("QNAM") && s.size >= 4) p.quest = ref(r, rd32(s.data));
                    else if (st == tag("PKCU") && s.size >= 8) p.tmpl = ref(r, rd32(s.data + 4));
                    else if (st == tag("ANAM")) {
                        OskRecPkaiInput in{};
                        in.kind = (u8)input_kind(zstr(s));
                        vals.push_back(in);
                    } else if (!vals.empty() && st == tag("CNAM")) {
                        OskRecPkaiInput &in = vals.back();
                        if (s.size >= 4) in.a = rd32(s.data);
                        else if (s.size >= 1) in.a = s.data[0];
                    } else if (!vals.empty() && st == tag("PLDT") && s.size >= 12) {
                        OskRecPkaiInput &in = vals.back();
                        u32 lt = rd32(s.data), u = rd32(s.data + 4);
                        in.sub = (u8)lt;
                        bool form = lt == OSK_PLOC_NEAR_REF || lt == OSK_PLOC_IN_CELL || lt == OSK_PLOC_OBJECT_ID ||
                                    lt == OSK_PLOC_NEAR_LINKED_REF;
                        in.a = form ? ref(r, u) : u;
                        std::memcpy(&in.b, s.data + 8, 4);
                    } else if (!vals.empty() && st == tag("PTDA") && s.size >= 12) {
                        OskRecPkaiInput &in = vals.back();
                        u32 tt = rd32(s.data), u = rd32(s.data + 4);
                        in.sub = (u8)tt;
                        bool form = tt == OSK_AITGT_REF || tt == OSK_AITGT_OBJECT_ID || tt == OSK_AITGT_LINKED_REF;
                        in.a = form ? ref(r, u) : u;
                        std::memcpy(&in.b, s.data + 8, 4);
                    } else if (!vals.empty() && st == tag("PDTO") && s.size >= 8) {
                        OskRecPkaiInput &in = vals.back();
                        u32 tt = rd32(s.data), u = rd32(s.data + 4);
                        in.sub = (u8)tt;
                        in.a = tt == 0 ? ref(r, u) : u;
                    } else if (st == tag("UNAM") && s.size >= 1) unam.push_back((int)(s8)s.data[0]);
                    else if (st == tag("XNAM")) phase = 1;
                    continue;
                }
                if (phase == 1) {
                    if (st == tag("ANAM")) {
                        p.tree.emplace_back();
                        cur = &p.tree.back();
                        cur->type = branch_of(zstr(s));
                        citc_left = 0;
                    } else if (!cur) {
                        if (st == tag("UNAM")) { phase = 2; if (s.size >= 1) name_idx = (int)(s8)s.data[0]; }
                    } else if (st == tag("CITC") && s.size >= 4) citc_left = rd32(s.data);
                    else if (st == tag("CTDA")) {
                        OskRecCond c;
                        if (rec::ctda_to_cond(lo, r, s, c)) cur->conds.push_back(c);
                        if (citc_left) citc_left--;
                    } else if (st == tag("CIS1") || st == tag("CIS2")) add_str(cur->conds, s);
                    else if (st == tag("PRCB") && s.size >= 4) cur->children = rd32(s.data);
                    else if (st == tag("PNAM") && cur->type < 0) cur->proc = proc_of(zstr(s));
                    else if (st == tag("FNAM") && s.size >= 4) cur->fnam = rd32(s.data);
                    else if (st == tag("PKC2") && s.size >= 1) cur->inputs.push_back(s.data[0]);
                    else if (st == tag("UNAM")) { phase = 2; if (s.size >= 1) name_idx = (int)(s8)s.data[0]; }
                    continue;
                }
            }
            for (size_t i = 0; i < vals.size(); i++) {
                int idx = i < unam.size() ? unam[i] : (int)i;
                vals[i].index = (u8)idx;
                p.values[idx] = vals[i];
            }
            packs[r.form_id] = std::move(p);
        } else if (t == tag("SMQN")) {
            u32 quest = 0;
            for (const Subrecord &s : d.subs()) {
                if (s.type == tag("NNAM") && s.size >= 4) quest = ref(r, rd32(s.data));
                else if (s.type == tag("RNAM") && s.size >= 4 && quest) { // stored in 1/24 hours
                    f32 h;
                    memcpy(&h, s.data, 4);
                    if (h > 0.f && h / 24.f > sm_hours[quest]) sm_hours[quest] = h / 24.f;
                }
            }
        } else if (t == tag("RACE")) {
            if (d.zstring(tag("EDID")).find("Horse") != std::string::npos) horse_races.insert(r.form_id);
            std::vector<u32> kw;
            if (const Subrecord *s = d.find(tag("KWDA")))
                for (u32 i = 0; i + 4 <= s->size; i += 4) kw.push_back(ref(r, rd32(s->data + i)));
            if (!kw.empty()) race_kw[r.form_id] = std::move(kw);
        } else if (t == tag("NPC_")) {
            Npc n;
            if (const Subrecord *s = d.find(tag("RNAM")); s && s->size >= 4) n.race = ref(r, rd32(s->data));
            if (const Subrecord *s = d.find(tag("TPLT")); s && s->size >= 4) n.tplt = ref(r, rd32(s->data));
            if (const Subrecord *s = d.find(tag("ACBS")); s && s->size >= 20) n.tflags = (u16)(s->data[18] | (s->data[19] << 8));
            if (const Subrecord *s = d.find(tag("DPLT")); s && s->size >= 4) n.dplt = ref(r, rd32(s->data));
            for (const auto &s : d.subs())
                if (s.type == tag("PKID") && s.size >= 4) n.pkid.push_back(ref(r, rd32(s.data)));
            npcs[r.form_id] = std::move(n);
        } else if (t == tag("FLST")) {
            std::vector<u32> v;
            for (const auto &s : d.subs())
                if (s.type == tag("LNAM") && s.size >= 4) v.push_back(ref(r, rd32(s.data)));
            flst[r.form_id] = std::move(v);
        } else if (t == tag("QUST")) {
            std::vector<u32> flat, fc, fi;
            s32 alias = -1;
            for (const auto &s : d.subs()) {
                if ((s.type == tag("ALST") || s.type == tag("ALLS")) && s.size >= 4) alias = (s32)rd32(s.data);
                else if (s.type == tag("ALED")) alias = -1;
                else if (s.type == tag("ALFR") && s.size >= 4) alias_refs.insert(ref(r, rd32(s.data)));
                else if (s.type == tag("ALPC") && s.size >= 4 && alias >= 0) {
                    flat.push_back((u32)alias);
                    flat.push_back(ref(r, rd32(s.data)));
                } else if (s.type == tag("ALFC") && s.size >= 4 && alias >= 0) {
                    fc.push_back((u32)alias);
                    fc.push_back(ref(r, rd32(s.data)));
                } else if (s.type == tag("ALFI") && s.size >= 4 && alias >= 0) {
                    fi.push_back((u32)alias);
                    fi.push_back(rd32(s.data));
                }
            }
            if (!fi.empty()) {
                OskRecList l = qafi.list(fi, 2);
                qafi.add(r.form_id, l);
                alias_fi += (int)l.count;
            }
            if (!fc.empty()) {
                OskRecList l = qafc.list(fc, 2);
                qafc.add(r.form_id, l);
                alias_fc += (int)l.count;
            }
            if (!flat.empty()) {
                OskRecList l = qapk.list(flat, 2);
                qapk.add(r.form_id, l);
                alias_pk += (int)l.count;
            }
        } else if (t == tag("SCEN")) {
            std::vector<u32> flat;
            bool in_phase = false, in_action = false;
            u32 index = 0;
            for (const auto &s : d.subs()) {
                if (s.type == tag("HNAM")) { in_phase = !in_phase; continue; }
                if (in_phase) continue;
                if (s.type == tag("ANAM")) {
                    if (!in_action) { in_action = true; index = 0; }
                    else in_action = false;
                    continue;
                }
                if (!in_action) continue;
                if (s.type == tag("INAM") && s.size >= 4) index = rd32(s.data);
                else if (s.type == tag("PNAM") && s.size >= 4) { flat.push_back(index); flat.push_back(ref(r, rd32(s.data))); }
            }
            if (!flat.empty()) {
                OskRecList l = scap.list(flat, 2);
                scap.add(r.form_id, l);
                scene_pk += (int)l.count;
            }
        }
    }

    // ---- PKAI ----
    TableBuilder pkai(OSK_FOURCC('P', 'K', 'A', 'I'), sizeof(OskRecPkai));
    std::set<u32> input_refs;  // refs named by inputs (for AREF)
    int proc_census[OSK_AIPROC_COUNT] = {};
    int leaves_total = 0, inputs_total = 0, missing_inputs = 0, no_tree = 0, ride_horse = 0, greet_locs = 0, cond_inputs = 0;
    for (auto &kv : packs) {
        const Pack &p = kv.second;
        // template chain
        std::vector<const Pack *> chain;
        const Pack *c = &p;
        for (int depth = 0; depth < 12 && c; depth++) {
            chain.push_back(c);
            if (!c->tmpl || c->tmpl == c->form) break;
            auto it = packs.find(c->tmpl);
            c = it == packs.end() ? nullptr : &it->second;
        }
        const Pack *treep = nullptr;
        for (const Pack *q : chain)
            if (!q->tree.empty()) { treep = q; break; }
        OskRecPkai row{};
        row.speed = p.speed;
        row.type = p.type;
        row.month = p.month; row.day_of_week = p.dow; row.date = p.date; row.hour = p.hour; row.minute = p.minute;
        row.duration = p.duration;
        row.pkdt_flags = p.pkdt_flags;
        row.quest = p.quest;
        row.flags = (u8)((p.quest ? OSK_PKAI_F_QUEST : 0) | (treep && treep != &p ? OSK_PKAI_F_TEMPLATE : 0) |
                         (p.vmad_frag ? OSK_PKAI_F_HAS_FRAGMENTS : 0) | (p.type == 19 ? OSK_PKAI_F_IS_TEMPLATE : 0) |
                         (p.pkdt_flags & 0x08000000u ? OSK_PKAI_F_UNARMED : 0));
        row.root_template = treep ? treep->form : 0;
        // "Ride Horse if Possible?" (Bool input named by the template): the runtime mounts the actor on a nearby horse
        if (treep)
            for (const auto &nm : treep->names)
                if (nm.second == "Ride Horse if Possible?")
                    for (const Pack *q : chain) {
                        auto it = q->values.find(nm.first);
                        if (it == q->values.end()) continue;
                        if (it->second.kind == OSK_AIIN_BOOL && it->second.a) { row.flags |= OSK_PKAI_F_RIDE_HORSE; ride_horse++; }
                        break;
                    }
        row.cond = add_conds(p.conds);
        std::vector<u32> leaves, inputs;
        if (!treep) no_tree++;
        if (treep) {
            // walk the pre-order tree with a stack of (branch, remaining children, accumulated conditions)
            struct Fr { int type; u32 left; std::vector<OskRecCond> conds; int depth; };
            std::vector<Fr> st;
            for (const Branch &b : treep->tree) {
                int parent = st.empty() ? OSK_AIBR_ROOT : st.back().type;
                int depth = (int)st.size();
                std::vector<OskRecCond> acc = st.empty() ? std::vector<OskRecCond>() : st.back().conds;
                acc.insert(acc.end(), b.conds.begin(), b.conds.end());
                if (b.type < 0) {
                    OskRecPkaiLeaf lf{};
                    lf.proc = (u8)b.proc;
                    lf.branch = (u8)parent;
                    lf.depth = (u8)(depth + 1);
                    lf.flags = (u8)(b.fnam & 0xFF);
                    lf.cond = add_conds(acc);
                    lf.input_first = (u32)(inputs.size() / 4);
                    lf.input_count = (u32)b.inputs.size();
                    for (u8 idx : b.inputs) {
                        OskRecPkaiInput in{};
                        bool found = false;
                        for (const Pack *q : chain) {
                            auto it = q->values.find(idx);
                            if (it != q->values.end()) { in = it->second; found = true; break; }
                        }
                        if (!found) { in.kind = OSK_AIIN_NONE; in.index = idx; missing_inputs += idx != 0xFF; }
                        if ((in.kind == OSK_AIIN_LOCATION && (in.sub == OSK_PLOC_NEAR_REF)) ||
                            ((in.kind == OSK_AIIN_SINGLE_REF || in.kind == OSK_AIIN_TARGET_SELECTOR) && in.sub == OSK_AITGT_REF))
                            if (in.a) input_refs.insert(in.a);
                        const u32 *w = (const u32 *)&in;
                        inputs.insert(inputs.end(), w, w + 4);
                    }
                    // T-QUEST8: a force greet's wait and trigger locations are used by the tree's conditions and the
                    // other leaves of the template only: they go to the procedure's inputs with a role
                    if (lf.proc == OSK_AIPROC_FORCE_GREET)
                        for (int role = OSK_AIIN_ROLE_WAIT; role <= OSK_AIIN_ROLE_TRIGGER; role++) {
                            const char *want = role == OSK_AIIN_ROLE_WAIT ? "npc wait location" : "trigger location";
                            const OskRecPkaiInput *v = nullptr;
                            for (const auto &nm : treep->names) {
                                if (strncasecmp(nm.second.c_str(), want, std::strlen(want)) != 0) continue;
                                for (const Pack *q : chain) {
                                    auto it = q->values.find(nm.first);
                                    if (it == q->values.end()) continue;
                                    if (it->second.kind == OSK_AIIN_LOCATION) v = &it->second;
                                    break;
                                }
                            }
                            if (!v) continue;
                            OskRecPkaiInput in = *v;
                            in.role = (u8)role;
                            if (in.sub == OSK_PLOC_NEAR_REF && in.a) input_refs.insert(in.a);
                            const u32 *w = (const u32 *)&in;
                            inputs.insert(inputs.end(), w, w + 4);
                            lf.input_count++;
                            greet_locs++;
                        }
                    const u32 *w = (const u32 *)&lf;
                    leaves.insert(leaves.end(), w, w + 5);
                    if (!row.proc) row.proc = lf.proc;
                    proc_census[lf.proc]++;
                    leaves_total++;
                    // this procedure consumed one child slot of its parent
                    while (!st.empty()) {
                        if (st.back().left) st.back().left--;
                        if (st.back().left) break;
                        st.pop_back();
                    }
                } else {
                    if (b.children == 0) {  // empty branch
                        while (!st.empty()) {
                            if (st.back().left) st.back().left--;
                            if (st.back().left) break;
                            st.pop_back();
                        }
                        continue;
                    }
                    st.push_back(Fr{b.type, b.children, acc, depth + 1});
                }
            }
        }
        // Inputs no procedure takes, only the conditions of the tree ("Unlock On Arrival?", "Allow Eating?" ...): after the
        // procedures' own, found by their index. Without them GetNumericPackageData has nothing to compare.
        if (treep) {
            std::unordered_set<int> have;
            for (size_t i = 0; i < inputs.size(); i += 4) {
                OskRecPkaiInput in;
                std::memcpy(&in, &inputs[i], sizeof in);
                if (in.kind != OSK_AIIN_NONE) have.insert(in.index);
            }
            std::map<int, OskRecPkaiInput> rest;
            for (const Pack *q : chain)
                for (const auto &v : q->values)
                    if (!have.count(v.first)) rest.emplace(v.first, v.second);
            for (const auto &v : rest) {
                if (v.second.a && ((v.second.kind == OSK_AIIN_LOCATION && v.second.sub == OSK_PLOC_NEAR_REF) ||
                                   ((v.second.kind == OSK_AIIN_SINGLE_REF || v.second.kind == OSK_AIIN_TARGET_SELECTOR) && v.second.sub == OSK_AITGT_REF)))
                    input_refs.insert(v.second.a);
                const u32 *w = (const u32 *)&v.second;
                inputs.insert(inputs.end(), w, w + 4);
                cond_inputs++;
            }
        }
        row.leaves = pkai.list(leaves, 5);
        row.inputs = pkai.list(inputs, 4);
        inputs_total += (int)(inputs.size() / 4);
        pkai.add(kv.first, row);
    }

    // ---- NPKG ----
    TableBuilder npkg(OSK_FOURCC('N', 'P', 'K', 'G'), sizeof(OskRecList));
    for (auto &kv : npcs) {
        const u32 npc = kv.first;
        const Npc *n = &kv.second;
        u32 cur = npc;
        for (int i = 0; i < 8; i++) {
            if (!(n->tflags & 0x20) || !n->tplt || !npcs.count(n->tplt)) break;
            cur = n->tplt;
            n = &npcs[cur];
        }
        std::vector<u32> out = n->pkid;
        const Npc *dn = &kv.second;
        for (int i = 0; i < 8 && (dn->tflags & 0x400) && dn->tplt && npcs.count(dn->tplt); i++) dn = &npcs[dn->tplt];
        if (dn->dplt)
            for (u32 pk : flst[dn->dplt])
                if (std::find(out.begin(), out.end(), pk) == out.end()) out.push_back(pk);
        if (out.empty()) continue;
        npkg.add(npc, npkg.list(out, 1));
    }

    // ---- HRSE: horse actor bases (mounts for "Ride Horse if Possible?" packages) ----
    TableBuilder hrse(OSK_FOURCC('H', 'R', 'S', 'E'), 4);
    for (auto &kv : npcs) {
        const Npc *n = &kv.second;
        for (int i = 0; i < 8 && !n->race && n->tplt && npcs.count(n->tplt); i++) n = &npcs[n->tplt];
        if (n->race && horse_races.count(n->race)) {
            u32 race = n->race;
            hrse.add(kv.first, race);
        }
    }

    // ---- KEEP: who looks after an interior (XILL) and whether it is a public one (DATA 0x20) ----
    TableBuilder keep(OSK_FOURCC('K', 'E', 'E', 'P'), sizeof(OskRecKeep));
    for (const Record &r : lo.records()) {
        if (r.type != tag("CELL") || r.parent_world || lo.winner(r.form_id) != &r) continue;
        RecordData cd;
        if (!lo.read(r, cd)) continue;
        const Subrecord *dt = cd.find(tag("DATA")), *own = cd.find(tag("XOWN")), *ill = cd.find(tag("XILL"));
        if (!dt || dt->size < 1 || !(dt->data[0] & 1) || (!own && !ill)) continue;
        OskRecKeep k{};
        k.flags = dt->data[0] | (dt->size > 1 ? (u32)dt->data[1] << 8 : 0u);
        if (ill && ill->size >= 4) {
            const u32 f = lo.resolve(r.plugin, rd32(ill->data));
            std::vector<u32> who;
            if (npcs.count(f)) who.push_back(f);
            else for (u32 m : flst[f]) if (npcs.count(m)) who.push_back(m);
            k.who = keep.list(who, 1);
        }
        keep.add(r.form_id, k);
    }

    // ---- FURN: furniture base forms (T-QUEST8: OnSit; records.osk 'FDIR' has no FURN) ----
    TableBuilder furn(OSK_FOURCC('F', 'U', 'R', 'N'), 4);
    for (u32 f : furn_forms) { u32 one = 1; furn.add(f, one); }

    // ---- references: TRIG, DOOR, AREF ----
    std::unordered_map<u32, RefInfo> rinfo;  // lazily filled for refs we need
    struct Pending { const Record *r; };
    std::unordered_map<u32, const Record *> refrec;
    refrec.reserve(refrs.size());
    for (const Record *r : refrs) refrec[r->form_id] = r;
    auto read_ref = [&](u32 form) -> const RefInfo & {
        auto it = rinfo.find(form);
        if (it != rinfo.end()) return it->second;
        RefInfo ri;
        auto rr = refrec.find(form);
        RecordData rd;
        if (rr != refrec.end() && lo.read(*rr->second, rd)) {
            const Record &r = *rr->second;
            ri.ok = true;
            ri.flags = r.flags;
            ri.world = r.parent_world;
            ri.cell = r.parent_world ? 0 : r.parent_cell;
            if (const Subrecord *s = rd.find(tag("NAME")); s && s->size >= 4) ri.base = ref(r, rd32(s->data));
            if (const Subrecord *s = rd.find(tag("DATA")); s && s->size >= 24)
                for (int i = 0; i < 3; i++) { ri.pos[i] = rdf(s->data + 4 * i); ri.rot[i] = rdf(s->data + 12 + 4 * i); }
            if (const Subrecord *s = rd.find(tag("XSCL")); s && s->size >= 4) ri.scale = rdf(s->data);
            for (const auto &s : rd.subs())
                if (s.type == tag("XLKR") && s.size >= 8) ri.linked.emplace_back(ref(r, rd32(s.data)), ref(r, rd32(s.data + 4)));
                else if (s.type == tag("XLKR") && s.size >= 4) ri.linked.emplace_back(0u, ref(r, rd32(s.data)));
        }
        return rinfo[form] = ri;
    };

    TableBuilder trig(OSK_FOURCC('T', 'R', 'I', 'G'), sizeof(OskRecTrig));
    TableBuilder door(OSK_FOURCC('D', 'O', 'O', 'R'), sizeof(OskRecDoor));
    int trig_alias = 0, trig_plain = 0;
    int trig_scripts_ref = 0, trig_scripts_base = 0, trig_shapes[5] = {};
    struct DoorRaw { u32 dest; f32 dpos[3], drot[3]; u32 xflags; bool locked, automatic; u32 world, cell; f32 pos[3]; u32 navm, tri; };
    std::unordered_map<u32, DoorRaw> doors;
    std::vector<nav::InnerDoor> inner_locked;
    std::vector<u32> actor_refs;
    for (const Record *rp : refrs) {
        const Record &r = *rp;
        if (r.type == tag("ACHR")) { actor_refs.push_back(r.form_id); continue; }
        if (!lo.read(r, d)) continue;
        const Subrecord *xprm = d.find(tag("XPRM"));
        const Subrecord *xtel = d.find(tag("XTEL"));
        if (!xtel && r.parent_cell && !r.parent_world) { /* a locked door inside (a jail cell's gate): parts the navmesh */
            const Subrecord *xloc = d.find(tag("XLOC"));
            const Subrecord *nm = d.find(tag("NAME"));
            const Subrecord *dt = d.find(tag("DATA"));
            const Record *b = nm && nm->size >= 4 ? lo.winner(ref(r, rd32(nm->data))) : nullptr;
            /* only a lock nobody picks (level 255, "requires key") in a place somebody owns: Dragonsreach's jail cell
             * 4A38C. A dungeon's pickable doors and its key doors stay on the way (MS04: Avanchnzel's gates parted it
             * from the marker, and the quest never got there) */
            bool owned = d.find(tag("XOWN")) != nullptr;
            if (!owned && xloc && xloc->size >= 1 && xloc->data[0] == 255) {
                RecordData cd;
                const Record *cr = lo.winner(r.parent_cell);
                owned = cr && lo.read(*cr, cd) && cd.find(tag("XOWN")) != nullptr;
            }
            if (xloc && xloc->size >= 1 && xloc->data[0] == 255 && owned && b && b->type == tag("DOOR") && dt && dt->size >= 12 &&
                !(r.flags & esm::REC_INITIALLY_DISABLED)) {
                nav::InnerDoor g;
                g.form = r.form_id;
                g.cell = r.parent_cell;
                for (int i = 0; i < 3; i++) g.pos[i] = rdf(dt->data + 4 * i);
                inner_locked.push_back(g);
            }
        }
        if (!xprm && !xtel) continue;
        u32 base = 0;
        if (const Subrecord *s = d.find(tag("NAME")); s && s->size >= 4) base = ref(r, rd32(s->data));
        f32 pos[3] = {0, 0, 0}, rot[3] = {0, 0, 0}, scale = 1.f;
        if (const Subrecord *s = d.find(tag("DATA")); s && s->size >= 24)
            for (int i = 0; i < 3; i++) { pos[i] = rdf(s->data + 4 * i); rot[i] = rdf(s->data + 12 + 4 * i); }
        if (const Subrecord *s = d.find(tag("XSCL")); s && s->size >= 4) scale = rdf(s->data);
        const u32 world = r.parent_world, cell = r.parent_world ? 0 : r.parent_cell;
        if (xtel && xtel->size >= 28) {
            DoorRaw dr{};
            dr.dest = ref(r, rd32(xtel->data));
            for (int i = 0; i < 3; i++) { dr.dpos[i] = rdf(xtel->data + 4 + 4 * i); dr.drot[i] = rdf(xtel->data + 16 + 4 * i); }
            dr.xflags = xtel->size >= 32 ? rd32(xtel->data + 28) : 0;
            dr.locked = d.find(tag("XLOC")) != nullptr;
            dr.automatic = auto_doors.count(base) != 0;
            if (const Subrecord *s = d.find(tag("XNDP")); s && s->size >= 6) {  // the navmesh triangle in front of it
                dr.navm = ref(r, rd32(s->data));
                dr.tri = (u32)(s->data[4] | s->data[5] << 8);
            }
            dr.world = world;
            dr.cell = cell;
            std::memcpy(dr.pos, pos, sizeof pos);
            doors[r.form_id] = dr;
        }
        if (xprm && xprm->size >= 32) {
            bool rs = d.find(tag("VMAD")) != nullptr, bs = vmad_forms.count(base) != 0;
            /* T-QUEST8: ... or the volume a quest alias names (its script sits on the alias: DA09's statue trigger) */
            const bool as = !rs && !bs && alias_refs.count(r.form_id) != 0;
            /* every volume of an activator, scripted or not (flags without OSK_TRIG_F_*_SCRIPT): a plugin's or a quest's
             * script may look at it without the volume carrying one itself */
            const bool plain = !rs && !bs && !as;
            if (plain && !acti_forms.count(base)) continue;
            trig_alias += as;
            trig_plain += plain;
            OskRecTrig t{};
            t.base = base;
            t.world = world;
            t.cell = cell;
            u32 shape = rd32(xprm->data + 28);
            if (shape > 4) shape = 1;
            t.flags = (rs ? OSK_TRIG_F_REF_SCRIPT : 0) | (bs ? OSK_TRIG_F_BASE_SCRIPT : 0) |
                      ((r.flags & esm::REC_INITIALLY_DISABLED) ? OSK_TRIG_F_INITIALLY_DISABLED : 0) | (shape << 16);
            for (int i = 0; i < 3; i++) { t.pos[i] = pos[i]; t.half[i] = rdf(xprm->data + 4 * i) * scale; }
            f32 m[12];
            world::skyrim_ref_matrix(pos, rot, 1.f, m);
            for (int i = 0; i < 3; i++)
                for (int j = 0; j < 3; j++) t.rot[i * 3 + j] = m[i * 4 + j];
            if (const Subrecord *s = d.find(tag("XESP")); s && s->size >= 5) {
                t.enable_parent = ref(r, rd32(s->data));
                t.enable_flags = s->data[4];
            }
            trig.add(r.form_id, t);
            trig_scripts_ref += rs;
            trig_scripts_base += bs;
            trig_shapes[shape]++;
        }
    }
    for (auto &kv : doors) {
        const DoorRaw &a = kv.second;
        OskRecDoor o{};
        o.world = a.world;
        o.cell = a.cell;
        std::memcpy(o.pos, a.pos, sizeof o.pos);
        o.dest_door = a.dest;
        auto it = doors.find(a.dest);
        if (it != doors.end()) { o.dest_world = it->second.world; o.dest_cell = it->second.cell; }
        std::memcpy(o.dest_pos, a.dpos, sizeof o.dest_pos);
        o.dest_rot_z = a.drot[2];
        o.flags = (a.xflags & 0xFF) | (a.locked ? 0x100u : 0u);
        door.add(kv.first, o);
    }
    // issue #21: the regions on either side of the doors
    std::vector<nav::TeleportDoor> tdoors;
    for (auto &kv : doors) {
        nav::TeleportDoor t;
        t.form = kv.first;
        t.dest = kv.second.dest;
        t.world = kv.second.world;
        t.cell = kv.second.cell;
        std::memcpy(t.pos, kv.second.pos, sizeof t.pos);
        std::memcpy(t.dest_pos, kv.second.dpos, sizeof t.dest_pos);
        t.navm = kv.second.navm;
        t.tri = kv.second.tri;
        t.automatic = kv.second.automatic;
        tdoors.push_back(t);
    }
    std::sort(tdoors.begin(), tdoors.end(), [](const auto &a, const auto &b) { return a.form < b.form; });
    nav::DoorRegions regions;
    nav::door_regions(lo, tdoors, regions, inner_locked);
    TableBuilder dnav(OSK_FOURCC('D', 'N', 'A', 'V'), sizeof(OskRecDoorNav));
    TableBuilder rgnr(OSK_FOURCC('R', 'G', 'N', 'R'), sizeof(OskRecList));
    TableBuilder rgnp(OSK_FOURCC('R', 'G', 'N', 'P'), sizeof(OskRecRegionMap));
    for (auto &kv : regions.doors) dnav.add(kv.first, kv.second);
    for (auto &kv : regions.reach) rgnr.add(kv.first, rgnr.list(kv.second, 1));
    for (auto &kv : regions.spaces) {
        std::vector<u32> flat(kv.second.points.size() * 2);
        std::memcpy(flat.data(), kv.second.points.data(), flat.size() * 4);
        OskRecRegionMap m{};
        m.points = rgnp.list(flat, 2);
        m.main = kv.second.main;
        rgnp.add(kv.first, m);
    }

    // AREF: refs named by package inputs, the XLKR targets of every actor, and the XLKR closure of those
    std::deque<std::pair<u32, int>> q;
    std::unordered_set<u32> aref_set;
    for (u32 f : input_refs) q.emplace_back(f, 0);
    for (u32 a : actor_refs) {
        const RefInfo &ri = read_ref(a);
        for (auto &l : ri.linked) if (l.second) q.emplace_back(l.second, 0);
    }
    while (!q.empty()) {
        auto [f, depth] = q.front();
        q.pop_front();
        if (aref_set.count(f)) continue;
        const RefInfo &ri = read_ref(f);
        if (!ri.ok) continue;
        aref_set.insert(f);
        if (depth < 256)
            for (auto &l : ri.linked) if (l.second && !aref_set.count(l.second)) q.emplace_back(l.second, depth + 1);
    }
    TableBuilder aref(OSK_FOURCC('A', 'R', 'E', 'F'), sizeof(OskRecAiRef));
    int aref_idle = 0, aref_furn = 0;
    for (u32 f : aref_set) {
        const RefInfo &ri = read_ref(f);
        OskRecAiRef a{};
        a.base = ri.base;
        a.world = ri.world;
        a.cell = ri.cell;
        std::memcpy(a.pos, ri.pos, sizeof a.pos);
        a.rot_z = ri.rot[2];
        auto rr = refrec.find(f);
        if (rr != refrec.end() && rr->second->type == tag("ACHR")) a.flags |= OSK_AREF_F_ACTOR;
        if (idlm_time.count(ri.base)) { a.flags |= OSK_AREF_F_IDLE_MARKER; a.param = idlm_time[ri.base]; aref_idle++; }
        if (furn_forms.count(ri.base)) { a.flags |= OSK_AREF_F_FURNITURE; aref_furn++; }
        if (doors.count(f)) a.flags |= OSK_AREF_F_DOOR;
        if (ri.flags & esm::REC_PERSISTENT) a.flags |= OSK_AREF_F_PERSISTENT;
        if (ri.flags & esm::REC_INITIALLY_DISABLED) a.flags |= OSK_AREF_F_INITIALLY_DISABLED;
        std::vector<u32> lk;
        for (auto &l : ri.linked) { lk.push_back(l.first); lk.push_back(l.second); }
        a.linked = aref.list(lk, 2);
        aref.add(f, a);
    }

    {   // condition function census of the pool (functions the runtime may not know yet)
        std::map<int, int> fc;
        int cur_pkg_ok = 0, cur_pkg = 0;
        for (u32 i = 0; i < ncond; i++) {
            OskRecCond c;
            std::memcpy(&c, cond_pool.data() + i * sizeof(OskRecCond), sizeof c);
            fc[c.func]++;
            if (c.func == 161) { cur_pkg++; cur_pkg_ok += packs.count(c.param1) != 0; }
        }
        appendf(rep, "  AICN functions:");
        for (auto &kv : fc) appendf(rep, " %d:%d", kv.first, kv.second);
        appendf(rep, "\n  func 161 (GetIsCurrentPackage) param1 is a PACK: %d/%d\n", cur_pkg_ok, cur_pkg);
    }
    // ---- payloads ----
    R.payloads.push_back(pkai.payload("quest_ai:PKAI"));
    R.payloads.push_back(pool_payload(OSK_FOURCC('A', 'I', 'C', 'N'), cond_pool, ncond, sizeof(OskRecCond), "quest_ai:AICN"));
    R.payloads.push_back(pool_payload(OSK_FOURCC('A', 'I', 'S', 'T'), str_pool, (u32)str_pool.size(), 1, "quest_ai:AIST"));
    R.payloads.push_back(qapk.payload("quest_ai:QAPK"));
    R.payloads.push_back(scap.payload("quest_ai:SCAP"));
    R.payloads.push_back(npkg.payload("quest_ai:NPKG"));
    R.payloads.push_back(trig.payload("quest_ai:TRIG"));
    R.payloads.push_back(door.payload("quest_ai:DOOR"));
    R.payloads.push_back(dnav.payload("quest_ai:DNAV"));
    R.payloads.push_back(rgnr.payload("quest_ai:RGNR"));
    R.payloads.push_back(rgnp.payload("quest_ai:RGNP"));
    R.payloads.push_back(aref.payload("quest_ai:AREF"));
    R.payloads.push_back(hrse.payload("quest_ai:HRSE"));
    R.payloads.push_back(furn.payload("quest_ai:FURN"));
    R.payloads.push_back(actv.payload("quest_ai:ACTV"));
    R.payloads.push_back(dest.payload("quest_ai:DEST"));
    R.payloads.push_back(qafc.payload("quest_ai:QAFC"));
    R.payloads.push_back(keep.payload("quest_ai:KEEP"));
    R.counts["KEEP"] = (int)keep.rows.size();
    for (const auto &sh : sm_hours) if (sh.second > 0.f) smhr.add(sh.first, sh.second);
    R.payloads.push_back(smhr.payload("quest_ai:SMHR"));
    R.counts["SMHR"] = (int)smhr.rows.size();
    for (const auto &rk : race_kw) rakw.add(rk.first, rakw.list(rk.second, 1));
    R.payloads.push_back(rakw.payload("quest_ai:RAKW"));
    R.payloads.push_back(qafi.payload("quest_ai:QAFI"));
    R.payloads.push_back(idlc.payload("quest_ai:IDLC"));
    R.counts["PKAI"] = (int)pkai.rows.size();
    R.counts["AICN"] = (int)ncond;
    R.counts["QAPK"] = (int)qapk.rows.size();
    R.counts["SCAP"] = (int)scap.rows.size();
    R.counts["NPKG"] = (int)npkg.rows.size();
    R.counts["TRIG"] = (int)trig.rows.size();
    R.counts["DOOR"] = (int)door.rows.size();
    R.counts["AREF"] = (int)aref.rows.size();
    R.counts["HRSE"] = (int)hrse.rows.size();
    R.counts["QAFC"] = (int)qafc.rows.size();
    R.counts["RAKW"] = (int)rakw.rows.size();
    R.counts["QAFI"] = (int)qafi.rows.size();
    R.counts["IDLC"] = (int)idlc.rows.size();
    R.counts["DEST"] = (int)dest.rows.size();

    appendf(rep, "quest AI tables (T-QUEST, osk/records_ai.h)\n");
    appendf(rep, "  HRSE %zu horse actor bases; %d packages ride a horse if possible\n", hrse.rows.size(), ride_horse);
    appendf(rep, "  QAFC %zu quests, %d alias factions (ALFC)\n", qafc.rows.size(), alias_fc);
    appendf(rep, "  TRIG: %d of them only named by a quest alias, %d of activators without a script\n", trig_alias, trig_plain);
    appendf(rep, "  RAKW %zu races with keywords; SMHR %zu quests with hours until reset\n", rakw.rows.size(), smhr.rows.size());
    appendf(rep, "  QAFI %zu quests, %d aliases forced into another (ALFI)\n", qafi.rows.size(), alias_fi);
    appendf(rep, "  IDLC %zu idles with a clip key derived from the animation event name\n", idlc.rows.size());
    appendf(rep, "  PKAI %zu packages (%d without a procedure tree in their template chain), %d leaves, %d inputs (%d "
                 "missing in the chain; index 255 = unused slot not counted), %u conditions in AICN\n", pkai.rows.size(), no_tree, leaves_total, inputs_total,
            missing_inputs, ncond);
    appendf(rep, "  AIST %zu condition strings, %d force greet wait / trigger locations, %d inputs only conditions use; FURN %zu furniture bases; ACTV %zu activatable bases\n", str_of.size(), greet_locs, cond_inputs, furn.rows.size(), actv.rows.size());
    static const char *kProc[] = {"none", "Travel", "Escort", "Follow", "FollowTo", "Patrol", "Wander", "Sandbox", "Sit",
                                  "Sleep", "Eat", "UseIdleMarker", "Activate", "Acquire", "HoldPosition", "Wait", "Guard",
                                  "ForceGreet", "Say", "UseWeapon", "UseMagic", "Shout", "Flee", "Find", "KeepAnEyeOn",
                                  "LockDoors", "UnlockDoors", "Orbit", "Hover", "FlightGrab", "DialogueActivate", "other"};
    appendf(rep, "  procedure leaves:");
    for (int i = 0; i < OSK_AIPROC_COUNT; i++) if (proc_census[i]) appendf(rep, " %s %d", kProc[i], proc_census[i]);
    appendf(rep, "\n  QAPK %zu quests, %d alias packages | SCAP %zu scenes, %d action packages | NPKG %zu NPC_\n",
            qapk.rows.size(), alias_pk, scap.rows.size(), scene_pk, npkg.rows.size());
    appendf(rep, "  TRIG %zu trigger volumes (ref scripts %d, base scripts %d; box %d sphere %d portal %d plane %d)\n",
            trig.rows.size(), trig_scripts_ref, trig_scripts_base, trig_shapes[1], trig_shapes[2], trig_shapes[3], trig_shapes[4]);
    appendf(rep, "  DOOR %zu teleport doors | AREF %zu refs (idle markers %d, furniture %d)\n", door.rows.size(),
            aref.rows.size(), aref_idle, aref_furn);
    rep += regions.report;
    return true;
}

}  // namespace ai
}  // namespace osk
