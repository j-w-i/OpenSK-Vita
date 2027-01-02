// Quest runtime tests (owner Q1): synthetic ESM (QUST/GLOB/LCTN/NPC_/ACHR/REFR + VMAD) -> records tables + bindings,
// synthetic PEX scripts -> VM; then quests, aliases, stage fragments, natives, objectives, HUD text, save/load.
// No Bethesda data.
#include "oskc_world_builders.h"
#include "script_pex_builder.h"

#include "oskc/ai_records.h"
#include "oskc/pex.h"
#include "oskc/records_convert.h"
#include "oskc/script_compile.h"
#include "oskc/script_vmad.h"

#include <osk/records_dialogue.h>
#include <osk/records_quest.h>
#include <osk/records_ai.h>
#include <osk/actor_values.h>

#include "quest/quest.h"
#include "script/script_vm.h"
extern "C" {
#include "game/rec_lookup.h"
#include "quest/quest_internal.h"  // Q3 tests: RefState flags (dead), osk_q_place (moved refs)
}

#include <cmath>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <strings.h>
#include <map>
#include <memory>

using namespace osk;
namespace esm = osk::esm;
using pexb::Fn;
using pexb::Obj;
using pexb::State;
using pexb::Prop;
using pexb::I;
using pexb::N;
using pexb::F;
using pexb::B;
using pexb::op;
using pexb::call;


enum : u8 { CALLMETHOD = 0x17, RET = 0x1A };

// ---------------------------------------------------------------- form ids
enum : u32 {
    QUEST = 0xA00, GLOBV = 0xA10, GLOBC = 0xA11, NPC = 0xA20, KW = 0xA30, LCRT = 0xA31, LOC = 0xA40, FACTN = 0xA50,
    WCELL = 0xA60, ACHR_BOSS = 0xA61, REF_CHEST = 0xA62, REF_MARKER = 0xA63, REF_CHILD = 0xA64, STAT = 0xA70,
    Q_NOLIST = 0xA01, Q_NOTYPE = 0xA02, LCRT_B = 0xA32, // required "reference of a type in that location" aliases
    Q_KEEPS = 0xA03, Q_WANTS = 0xA04, Q_WANTS_PLACE = 0xA05, Q_WANTS_TYPE = 0xA06, Q_SHARES = 0xA07, // what is reserved
    NPC_TRAITS = 0xA21, VTYP_A = 0xA80,
    // T-QUEST7: a second location (the world's own), an exterior cell with its own location, a lever, what it activates
    // (T7B, linked to T7C), a ref that starts disabled, a shout trigger (base script, non-persistent), a scripted effect
    LOC3 = 0xA42, T8PERK = 0xA90, T8BTN = 0xA91, T8FN = 0xA92, // T-QUEST8
    LOC2 = 0xA41, XCELL = 0xAB0, T7LEVER = 0xAB1, T7B = 0xAB2, T7C = 0xAB3, T7FOG = 0xAB4, T7ACTI = 0xAB5, T7MGEF = 0xAB6,
    // T-CHARS4 hostility: predator (Unaggressive + aggro radius + Foolhardy), deer (same, Cowardly), bandit (Very
    // Aggressive), a creature that takes its AI data from the predator (TPLT, ACBS template flag 0x10)
    FACT_BRAWL = 0xA1F, NPC_WOLF = 0xA22, NPC_DEER = 0xA23, NPC_RAIDER = 0xA24, NPC_TPL_WOLF = 0xA25, NPC_TPL_STATS = 0xA26,
    // Q3: the game clock globals (Skyrim.esm form ids and record values)
    G_YEAR = 0x35, G_MONTH = 0x36, G_DAY = 0x37, G_HOUR = 0x38, G_DAYS = 0x39, G_TIMESCALE = 0x3A
};

// ---------------------------------------------------------------- scripts
static Fn native_fn(const std::string &name, const std::string &ret, std::vector<std::pair<std::string, std::string>> params,
                    bool global = false) {
    Fn f;
    f.name = name;
    f.ret = ret;
    f.flags = (u8)(2 | (global ? 1 : 0));
    f.params = std::move(params);
    return f;
}
static Obj base(const std::string &name, const std::string &parent, std::vector<Fn> fns) {
    Obj o;
    o.name = name;
    o.parent = parent;
    State s;
    s.fns = std::move(fns);
    o.states.push_back(s);
    return o;
}

static std::vector<Obj> make_scripts() {
    std::vector<Obj> v;
    v.push_back(base("Form", "", {native_fn("HasKeyword", "Bool", {{"Keyword", "akKeyword"}}),
                                  native_fn("RegisterForSingleUpdate", "None", {{"Float", "afInterval"}}),
                                  native_fn("RegisterForAnimationEvent", "Bool", {{"ObjectReference", "akSender"}, {"String", "asEventName"}})}));
    v.push_back(base("Keyword", "Form", {}));
    v.push_back(base("ObjectReference", "Form",
                     {native_fn("PlayAnimation", "Bool", {{"String", "asAnimation"}}), native_fn("Disable", "None", {{"Bool", "abFadeOut"}}), native_fn("DisableNoWait", "None", {{"Bool", "abFadeOut"}}), native_fn("Enable", "None", {{"Bool", "abFadeIn"}}), native_fn("IsDisabled", "Bool", {}),
                      native_fn("GetLinkedRef", "ObjectReference", {{"Keyword", "apKeyword"}}),
                      native_fn("Activate", "Bool", {{"ObjectReference", "akActivator"}, {"Bool", "abDefault"}}),
                      native_fn("Is3DLoaded", "Bool", {})}));
    v.push_back(base("Actor", "ObjectReference",
                     {native_fn("SetFactionRank", "None", {{"Faction", "akFaction"}, {"Int", "aiRank"}}),
                      native_fn("AddPerk", "None", {{"Perk", "akPerk"}}), native_fn("PlayIdle", "Bool", {{"Form", "akIdle"}}),
                      native_fn("IsInFaction", "Bool", {{"Faction", "akFaction"}}),
                      native_fn("SetActorValue", "None", {{"String", "asValueName"}, {"Float", "afValue"}}),
                      native_fn("GetActorValue", "Float", {{"String", "asValueName"}})}));
    v.push_back(base("Faction", "Form", {}));
    v.push_back(base("Location", "Form", {native_fn("IsChild", "Bool", {{"Location", "akOther"}})}));
    v.push_back(base("Perk", "Form", {}));
    v.push_back(base("Quest", "Form",
                     {native_fn("SetCurrentStageID", "Bool", {{"Int", "aiStageID"}}),
                      native_fn("GetCurrentStageID", "Int", {}),
                      native_fn("SetObjectiveDisplayed", "None", {{"Int", "aiObjective"}, {"Bool", "abDisplayed"}, {"Bool", "abForce"}}),
                      native_fn("SetObjectiveCompleted", "None", {{"Int", "aiObjective"}, {"Bool", "abCompleted"}})}));
    v.push_back(base("Alias", "", {native_fn("GetOwningQuest", "Quest", {})}));
    v.push_back(base("ReferenceAlias", "Alias", {native_fn("GetReference", "ObjectReference", {})}));
    v.push_back(base("GlobalVariable", "Form", {native_fn("GetValue", "Float", {}), native_fn("SetValue", "None", {{"Float", "afValue"}})}));
    {
        Obj o;
        o.name = "QF_Test";
        o.parent = "Quest";
        o.vars = {{"ReferenceAlias", "::Alias_Boss_var", pexb::None()}, {"GlobalVariable", "::MyGlobal_var", pexb::None()},
                  {"Keyword", "::LinkKW_var", pexb::None()}, {"Faction", "::Fac_var", pexb::None()}};
        for (auto &p : std::vector<std::pair<std::string, std::string>>{{"Alias_Boss", "ReferenceAlias"}, {"MyGlobal", "GlobalVariable"},
                                                                        {"LinkKW", "Keyword"}, {"Fac", "Faction"}}) {
            Prop pr;
            pr.name = p.first;
            pr.type = p.second;
            pr.flags = 7;
            pr.autovar = "::" + p.first + "_var";
            o.props.push_back(pr);
        }
        State s;
        Fn f0;  // stage 0: show objective 10
        f0.name = "Fragment_0";
        f0.locals = {{"None", "::NoneVar"}};
        f0.code = {call(CALLMETHOD, {I("SetObjectiveDisplayed"), I("self"), I("::NoneVar")}, {N(10), B(true), B(false)})};
        s.fns.push_back(f0);
        Fn f1;  // stage 10: boss.Disable(); boss faction rank; global = 7; linked ref check; SetStage(20)
        f1.name = "Fragment_10";
        f1.locals = {{"None", "::NoneVar"}, {"ObjectReference", "::ref"}, {"Actor", "::act"}, {"Bool", "::b"},
                     {"ObjectReference", "::lk"}};
        f1.code = {call(CALLMETHOD, {I("GetReference"), I("::Alias_Boss_var"), I("::ref")}, {}),
                   call(CALLMETHOD, {I("Disable"), I("::ref"), I("::NoneVar")}, {B(false)}),
                   op(0x0E, {I("::act"), I("::ref")}),
                   call(CALLMETHOD, {I("SetFactionRank"), I("::act"), I("::NoneVar")}, {I("::Fac_var"), N(3)}),
                   call(CALLMETHOD, {I("SetActorValue"), I("::act"), I("::NoneVar")}, {pexb::S("Aggression"), F(2.f)}),
                   call(CALLMETHOD, {I("SetValue"), I("::MyGlobal_var"), I("::NoneVar")}, {F(7.f)}),
                   call(CALLMETHOD, {I("GetLinkedRef"), I("::ref"), I("::lk")}, {I("::LinkKW_var")}),
                   call(CALLMETHOD, {I("Disable"), I("::lk"), I("::NoneVar")}, {B(false)}),
                   call(CALLMETHOD, {I("SetCurrentStageID"), I("self"), I("::b")}, {N(20)})};
        s.fns.push_back(f1);
        Fn f2;  // stage 20: complete objective 10
        f2.name = "Fragment_20";
        f2.locals = {{"None", "::NoneVar"}};
        f2.code = {call(CALLMETHOD, {I("SetObjectiveCompleted"), I("self"), I("::NoneVar")}, {N(10), B(true)})};
        s.fns.push_back(f2);
        o.states.push_back(s);
        v.push_back(o);
    }
    // T-QUEST7: T7Ref notes each event in a variable; OnActivate asks for an update (only T7Upd, the other script on the
    // same ref, has an OnUpdate) and registers 100 animation events, OnHit one more and enables the linked ref
    v.push_back(base("ActiveMagicEffect", "", {}));
    v.push_back(base("MagicEffect", "Form", {}));
    v.push_back(base("Spell", "Form", {}));
    {
        auto note = [](const char *name, std::vector<std::pair<std::string, std::string>> params, const char *var) {
            Fn f;
            f.name = name;
            f.params = std::move(params);
            f.locals = {{"None", "::NoneVar"}, {"Bool", "::b"}, {"ObjectReference", "::lk"}};
            f.code = {op(0x0D, {I(var), B(true)})};
            return f;
        };
        auto obj = [](const char *name, const char *parent, std::vector<Fn> fns) {
            Obj o;
            o.name = name;
            o.parent = parent;
            for (const auto &f : fns) o.vars.push_back({"Bool", f.code[0].args[0].s, B(false)}); // the variable each notes
            State s;
            s.fns = std::move(fns);
            o.states.push_back(s);
            return o;
        };
        Fn hit = note("OnHit", {{"ObjectReference", "a"}, {"Form", "src"}, {"Form", "p"}, {"Bool", "b1"}, {"Bool", "b2"}, {"Bool", "b3"}, {"Bool", "b4"}}, "t7hit");
        hit.code.push_back(call(CALLMETHOD, {I("RegisterForAnimationEvent"), I("self"), I("::b")}, {I("self"), pexb::S("Late")}));
        hit.code.push_back(call(CALLMETHOD, {I("GetLinkedRef"), I("self"), I("::lk")}, {pexb::None()}));
        hit.code.push_back(call(CALLMETHOD, {I("Enable"), I("::lk"), I("::NoneVar")}, {B(false)}));
        Fn act = note("OnActivate", {{"ObjectReference", "a"}}, "t7act");
        act.code.push_back(call(CALLMETHOD, {I("RegisterForSingleUpdate"), I("self"), I("::NoneVar")}, {F(0.05f)}));
        for (int i = 0; i < 100; i++)
            act.code.push_back(call(CALLMETHOD, {I("RegisterForAnimationEvent"), I("self"), I("::b")}, {I("self"), pexb::S("E" + std::to_string(i))}));
        v.push_back(obj("T7Ref", "ObjectReference", {hit, act, note("OnLoad", {}, "t7load")}));
        v.push_back(obj("T7Upd", "ObjectReference", {note("OnUpdate", {}, "t7upd")}));
        v.push_back(obj("T7ShoutTrigger", "ObjectReference", {note("OnHit", hit.params, "t7hit")}));
        v.push_back(obj("T7Fx", "ActiveMagicEffect", {note("OnEffectStart", {{"Actor", "t"}, {"Actor", "c"}}, "t7fx"),
                                                      note("OnEffectFinish", {{"Actor", "t"}, {"Actor", "c"}}, "t7end")}));
    }
    // T-QUEST8: T8Alias (alias 1: the chest) counts what happens to it; T8Button activates itself while in a state that
    // does not hear it; T8Fn calls natives for the tests
    {
        auto count = [](const char *name, std::vector<std::pair<std::string, std::string>> params, const char *var) {
            Fn f;
            f.name = name;
            f.params = std::move(params);
            f.locals = {{"None", "::NoneVar"}, {"Bool", "::b"}, {"Actor", "::act"}};
            f.code = {op(0x01, {I(var), I(var), N(1)})};
            return f;
        };
        Obj o;
        o.name = "T8Alias";
        o.parent = "ReferenceAlias";
        State s;
        for (const char *n : {"OnTriggerEnter", "OnTrigger", "OnTriggerLeave", "OnActivate"}) {
            o.vars.push_back({"Int", std::string("n") + n, N(0)});
            s.fns.push_back(count(n, {{"ObjectReference", "a"}}, (std::string("n") + n).c_str()));
        }
        o.states.push_back(s);
        v.push_back(o);
        Obj b;
        b.name = "T8Button";
        b.parent = "ObjectReference";
        b.auto_state = "active";
        b.vars = {{"Int", "pressed", N(0)}};
        b.states.push_back(State{});
        State act;
        act.name = "active";
        Fn f = count("OnActivate", {{"ObjectReference", "a"}}, "pressed");
        f.code.push_back(op(0x0D, {I("::state"), pexb::S("inactive")}));
        f.code.push_back(call(CALLMETHOD, {I("Activate"), I("self"), I("::b")}, {I("self"), B(false)}));
        f.code.push_back(op(0x0D, {I("::state"), pexb::S("active")}));
        act.fns.push_back(f);
        b.states.push_back(act);
        State in;
        in.name = "inactive";
        b.states.push_back(in);
        v.push_back(b);
        Obj t;
        t.name = "T8Fn";
        t.parent = "ObjectReference";
        t.vars = {{"Bool", "child", B(false)}, {"Int", "heard", N(0)}};
        State ts;
        Fn c;
        c.name = "Child";
        c.params = {{"Location", "a"}, {"Location", "b"}};
        c.code = {call(CALLMETHOD, {I("IsChild"), I("a"), I("child")}, {I("b")})};
        ts.fns.push_back(c);
        Fn k;
        k.name = "Perk";
        k.params = {{"Actor", "a"}, {"Perk", "p"}};
        k.locals = {{"None", "::NoneVar"}};
        k.code = {call(CALLMETHOD, {I("AddPerk"), I("a"), I("::NoneVar")}, {I("p")})};
        ts.fns.push_back(k);
        Fn l;
        l.name = "Listen";
        l.params = {{"String", "n"}};
        l.locals = {{"Bool", "::b"}};
        l.code = {call(CALLMETHOD, {I("RegisterForAnimationEvent"), I("self"), I("::b")}, {I("self"), I("n")})};
        ts.fns.push_back(l);
        Fn lt;
        lt.name = "ListenTo";
        lt.params = {{"Actor", "a"}, {"String", "n"}};
        lt.locals = {{"Bool", "::b"}};
        lt.code = {call(CALLMETHOD, {I("RegisterForAnimationEvent"), I("self"), I("::b")}, {I("a"), I("n")})};
        ts.fns.push_back(lt);
        Fn id;
        id.name = "Idle";
        id.params = {{"Actor", "a"}, {"Form", "i"}};
        id.locals = {{"Bool", "::b"}};
        id.code = {call(CALLMETHOD, {I("PlayIdle"), I("a"), I("::b")}, {I("i")})};
        ts.fns.push_back(id);
        Fn pl;
        pl.name = "Plays";
        pl.params = {{"String", "n"}};
        pl.locals = {{"Bool", "::b"}};
        pl.code = {call(CALLMETHOD, {I("PlayAnimation"), I("self"), I("::b")}, {I("n")})};
        ts.fns.push_back(pl);
        Fn va;
        va.name = "Vanish";
        va.params = {{"Actor", "a"}, {"Actor", "b"}};
        va.locals = {{"None", "::NoneVar"}};
        va.code = {call(CALLMETHOD, {I("DisableNoWait"), I("a"), I("::NoneVar")}, {B(true)}),
                   call(CALLMETHOD, {I("Disable"), I("b"), I("::NoneVar")}, {B(true)}), op(0x01, {I("heard"), I("heard"), N(1)})};
        ts.fns.push_back(va);
        ts.fns.push_back(count("OnAnimationEvent", {{"ObjectReference", "a"}, {"String", "n"}}, "heard"));
        t.states.push_back(ts);
        v.push_back(t);
    }
    return v;
}

// ---------------------------------------------------------------- ESM
static Bytes wstr(const std::string &s) { Bytes b = pod((u16)s.size()); b.insert(b.end(), s.begin(), s.end()); return b; }
static Bytes vobj(u32 form, s16 alias) { return cat({pod((u16)0), pod(alias), pod(form)}); }  // obj format 2
static Bytes vmad_quest() {
    Bytes b = cat({pod((s16)5), pod((s16)2), pod((u16)1)});
    // script QF_Test with 4 object properties
    b = cat({b, wstr("QF_Test"), pod((u8)0), pod((u16)4)});
    auto oprop = [&](const char *n, u32 form, s16 alias) { b = cat({b, wstr(n), pod((u8)1), pod((u8)1), vobj(form, alias)}); };
    oprop("Alias_Boss", QUEST, 0);
    oprop("MyGlobal", GLOBV, -1);
    oprop("LinkKW", KW, -1);
    oprop("Fac", FACTN, -1);
    // fragments
    b = cat({b, pod((u8)2), pod((u16)3), wstr("QF_Test")});
    for (u16 st : {0, 10, 20}) {
        char fn[32];
        std::snprintf(fn, sizeof fn, "Fragment_%u", st);
        b = cat({b, pod(st), pod((u16)0), pod((s32)0), pod((u8)1), wstr("QF_Test"), wstr(fn)});
    }
    // T-QUEST8: one alias script (alias 1, the chest)
    b = cat({b, pod((u16)1), vobj(QUEST, 1), pod((s16)5), pod((s16)2), pod((u16)1), wstr("T8Alias"), pod((u8)0), pod((u16)0)});
    return b;
}

static Bytes vmad_scripts(std::vector<std::string> names) {  // T-QUEST7: scripts without properties
    Bytes b = cat({pod((s16)5), pod((s16)2), pod((u16)names.size())});
    for (auto &n : names) b = cat({b, wstr(n), pod((u8)0), pod((u16)0)});
    return b;
}

static Bytes acbs_tpl(u16 template_flags) {  // ACBS: 24 bytes, template flags @18
    Bytes b(24, 0);
    std::memcpy(&b[18], &template_flags, 2);
    return b;
}

static Bytes make_plugin() {
    Bytes glob = group(label_tag("GLOB"), 0,
                       cat({record("GLOB", 0, GLOBV, cat({sub("EDID", zs("MyGlobal")), sub("FNAM", Bytes{'s'}), sub("FLTV", pod(5.f))})),
                            record("GLOB", 0x40, GLOBC, cat({sub("EDID", zs("ConstGlobal")), sub("FNAM", Bytes{'f'}), sub("FLTV", pod(1.5f))})),
                            record("GLOB", 0, G_YEAR, cat({sub("EDID", zs("GameYear")), sub("FNAM", Bytes{'s'}), sub("FLTV", pod(201.f))})),
                            record("GLOB", 0, G_MONTH, cat({sub("EDID", zs("GameMonth")), sub("FNAM", Bytes{'s'}), sub("FLTV", pod(7.f))})),
                            record("GLOB", 0, G_DAY, cat({sub("EDID", zs("GameDay")), sub("FNAM", Bytes{'s'}), sub("FLTV", pod(17.f))})),
                            record("GLOB", 0, G_HOUR, cat({sub("EDID", zs("GameHour")), sub("FNAM", Bytes{'f'}), sub("FLTV", pod(8.f))})),
                            record("GLOB", 0, G_DAYS, cat({sub("EDID", zs("GameDaysPassed")), sub("FNAM", Bytes{'f'}), sub("FLTV", pod(1.f))})),
                            record("GLOB", 0, G_TIMESCALE, cat({sub("EDID", zs("TimeScale")), sub("FNAM", Bytes{'f'}), sub("FLTV", pod(20.f))}))}));
    Bytes kywd = group(label_tag("KYWD"), 0, record("KYWD", 0, KW, sub("EDID", zs("LinkKW"))));
    Bytes fact = group(label_tag("FACT"), 0, record("FACT", 0, FACTN, cat({sub("EDID", zs("BanditFaction")), sub("DATA", pod((u32)0))})));
    fact = group(label_tag("FACT"), 0, cat({record("FACT", 0, FACTN, cat({sub("EDID", zs("BanditFaction")), sub("DATA", pod((u32)0))})),
                                            record("FACT", 0, FACT_BRAWL, cat({sub("EDID", zs("BrawlFaction")), sub("DATA", pod((u32)2))}))})); // "special combat"
    Bytes npc = group(label_tag("NPC_"), 0,
                      cat({record("NPC_", 0, NPC, cat({sub("EDID", zs("BanditChief")), sub("FULL", zs("Bandit Chief")),
                                                       sub("KWDA", pod((u32)KW)), sub("KSIZ", pod((u32)1))})),
                           // Q3: the traits NPC_ a leveled actor resolves to (game: osk_actors_traits_npc)
                           record("NPC_", 0, NPC_TRAITS, cat({sub("EDID", zs("BanditTraits")), sub("VTCK", pod((u32)VTYP_A))})),
                           // T-CHARS4: AIDT aggression, confidence, energy, morality, mood, assistance, aggro-radius flag
                           record("NPC_", 0, NPC_WOLF, cat({sub("EDID", zs("EncWolf")), sub("AIDT", Bytes{0, 4, 50, 3, 0, 2, 1, 0})})),
                           record("NPC_", 0, NPC_DEER, cat({sub("EDID", zs("EncDeer")), sub("AIDT", Bytes{0, 0, 50, 3, 0, 0, 1, 0})})),
                           record("NPC_", 0, NPC_RAIDER, cat({sub("EDID", zs("Raider")), sub("AIDT", Bytes{2, 3, 50, 0, 0, 1, 0, 0})})),
                           record("NPC_", 0, NPC_TPL_WOLF, cat({sub("EDID", zs("LvlWolf")), sub("ACBS", acbs_tpl(0x10)),
                                                                sub("TPLT", pod((u32)NPC_WOLF)), sub("AIDT", Bytes(8, 0))})),
                           record("NPC_", 0, NPC_TPL_STATS, cat({sub("EDID", zs("LvlWolfStats")), sub("ACBS", acbs_tpl(0x02)),
                                                                 sub("TPLT", pod((u32)NPC_WOLF)), sub("AIDT", Bytes(8, 0))}))}));
    Bytes vtyp = group(label_tag("VTYP"), 0, record("VTYP", 0, VTYP_A, sub("EDID", zs("MaleBandit"))));
    Bytes lcsr = cat({pod((u32)LCRT), pod((u32)REF_MARKER), pod((u32)0x3C), pod((s16)0), pod((s16)0)});
    Bytes lctn = group(label_tag("LCTN"), 0,
                       cat({record("LCTN", 0, LOC, cat({sub("EDID", zs("TestDungeon")), sub("FULL", zs("Test Dungeon")), sub("LCSR", lcsr)})),
                            record("LCTN", 0, LOC2, sub("EDID", zs("TestHold"))),
                            // T-QUEST8: a town of that hold
                            record("LCTN", 0, LOC3, cat({sub("EDID", zs("TestTown")), sub("PNAM", pod((u32)LOC2))}))}));
    // quest: start-game enabled, stages 0 (start-up) / 10 / 20 (complete) / 30 (complete, no fragment),
    // objective 10, 4 aliases
    Bytes q;
    q = cat({sub("EDID", zs("TestQuest")), sub("VMAD", vmad_quest()), sub("FULL", zs("The Test")),
             sub("DNAM", cat({pod((u16)OSK_QUST_F_START_GAME_ENABLED), pod((u8)50), pod((u8)0), pod((u32)0), pod((u32)6)})),
             sub("INDX", cat({pod((u16)0), pod((u8)OSK_QSTAGE_F_START_UP), pod((u8)0)})), sub("QSDT", pod((u8)0)),
             sub("INDX", cat({pod((u16)10), pod((u8)0), pod((u8)0)})), sub("QSDT", pod((u8)0)), sub("CNAM", zs("Journal ten")),
             sub("INDX", cat({pod((u16)20), pod((u8)0), pod((u8)0)})), sub("QSDT", pod((u8)OSK_QLOG_F_COMPLETE_QUEST)),
             sub("QOBJ", pod((u16)10)), sub("FNAM", pod((u32)0)), sub("NNAM", zs("Defeat <Alias=Boss> in <Alias=Loc>")),
             sub("QSTA", cat({pod((s32)0), pod((u32)0)})),
             sub("QOBJ", pod((u16)12)), sub("FNAM", pod((u32)1)), sub("NNAM", zs("Leave <Alias=Loc>")), sub("ANAM", pod((u32)4)),
             sub("ALST", pod((u32)0)), sub("ALID", zs("Boss")), sub("FNAM", pod((u32)0)), sub("ALUA", pod((u32)NPC)), sub("ALED", {}),
             sub("ALST", pod((u32)1)), sub("ALID", zs("Chest")), sub("FNAM", pod((u32)0)), sub("ALFR", pod((u32)REF_CHEST)), sub("ALED", {}),
             sub("ALLS", pod((u32)2)), sub("ALID", zs("Loc")), sub("FNAM", pod((u32)0)), sub("ALFL", pod((u32)LOC)), sub("ALED", {}),
             sub("ALST", pod((u32)3)), sub("ALID", zs("Marker")), sub("FNAM", pod((u32)0)), sub("ALFA", pod((u32)2)),
             sub("ALRT", pod((u32)LCRT)), sub("ALED", {})});
    // two quests that need a reference of a type LOC has none of: from LOC2 (no list of references at all) and from LOC
    auto needs = [](const char *edid, u32 loc) {
        return cat({sub("EDID", zs(edid)), sub("DNAM", cat({pod((u16)0), pod((u8)50), pod((u8)0), pod((u32)0), pod((u32)6)})), sub("ANAM", pod((u32)2)),
                    sub("ALLS", pod((u32)0)), sub("ALID", zs("Place")), sub("FNAM", pod((u32)0)), sub("ALFL", pod(loc)), sub("ALED", {}),
                    sub("ALST", pod((u32)1)), sub("ALID", zs("Thing")), sub("FNAM", pod((u32)0)), sub("ALFA", pod((u32)0)), sub("ALRT", pod((u32)LCRT_B)), sub("ALED", {})});
    };
    // the chest by name, a place by name, the marker by its type there; with the flags of each
    auto wants = [](const char *edid, u32 named, u32 place, u32 typed) {
        return cat({sub("EDID", zs(edid)), sub("DNAM", cat({pod((u16)0), pod((u8)50), pod((u8)0), pod((u32)0), pod((u32)6)})), sub("ANAM", pod((u32)3)),
                    sub("ALST", pod((u32)0)), sub("ALID", zs("Chest")), sub("FNAM", pod(named)), sub("ALFR", pod((u32)REF_CHEST)), sub("ALED", {}),
                    sub("ALLS", pod((u32)1)), sub("ALID", zs("Place")), sub("FNAM", pod(place)), sub("ALFL", pod((u32)LOC)), sub("ALED", {}),
                    sub("ALST", pod((u32)2)), sub("ALID", zs("Marker")), sub("FNAM", pod(typed)), sub("ALFA", pod((u32)1)), sub("ALRT", pod((u32)LCRT)), sub("ALED", {})});
    };
    Bytes qust = group(label_tag("QUST"), 0, cat({record("QUST", 0, QUEST, q), record("QUST", 0, Q_NOLIST, needs("NeedsNoList", LOC2)),
                                                  record("QUST", 0, Q_NOTYPE, needs("NeedsNoType", LOC)),
                                                  record("QUST", 0, Q_KEEPS, wants("Keeps", 1, 1, 1)), record("QUST", 0, Q_WANTS, wants("Wants", 0, 0x200, 0x200)),
                                                  record("QUST", 0, Q_WANTS_PLACE, wants("WantsPlace", 0x200, 0, 0x200)), record("QUST", 0, Q_WANTS_TYPE, wants("WantsType", 0x200, 0x200, 0)),
                                                  record("QUST", 0, Q_SHARES, wants("Shares", 0x200, 0x200, 0x200))}));
    // world: persistent cell with the boss (ACHR, linked to the marker), the chest, the marker, and an enable child
    Bytes pcell = record("CELL", esm::REC_PERSISTENT, WCELL, cat({sub("DATA", pod((u16)0))}));
    Bytes boss = record("ACHR", esm::REC_PERSISTENT, ACHR_BOSS,
                        cat({sub("NAME", pod((u32)NPC)), sub("XLKR", cat({pod((u32)KW), pod((u32)REF_MARKER)})),
                             sub("DATA", floats({100, 200, 0, 0, 0, 0}))}));
    Bytes chest = record("REFR", esm::REC_PERSISTENT, REF_CHEST, cat({sub("NAME", pod((u32)STAT)), sub("DATA", floats({4096.f * 5, 0, 0, 0, 0, 0}))}));
    Bytes marker = record("REFR", esm::REC_PERSISTENT, REF_MARKER, cat({sub("NAME", pod((u32)STAT)), sub("DATA", floats({300, 200, 0, 0, 0, 0}))}));
    Bytes child = record("REFR", esm::REC_PERSISTENT, REF_CHILD,
                         cat({sub("NAME", pod((u32)STAT)), sub("XESP", cat({pod((u32)REF_MARKER), pod((u8)1), Bytes(3, 0)})),
                              sub("DATA", floats({310, 200, 0, 0, 0, 0}))}));
    // T-QUEST7: T7B is activated by the lever (XAPR) and linked to T7C, which starts disabled
    Bytes lever = record("REFR", esm::REC_PERSISTENT, T7LEVER, cat({sub("NAME", pod((u32)STAT)), sub("DATA", floats({400, 200, 0, 0, 0, 0}))}));
    Bytes t7b = record("REFR", esm::REC_PERSISTENT, T7B,
                       cat({sub("VMAD", vmad_scripts({"T7Ref", "T7Upd"})), sub("NAME", pod((u32)STAT)),
                            sub("XAPR", cat({pod((u32)T7LEVER), pod(0.2f)})), sub("XLKR", cat({pod((u32)0), pod((u32)T7C)})),
                            sub("DATA", floats({500, 200, 0, 0, 0, 0}))}));
    Bytes t7c = record("REFR", esm::REC_PERSISTENT | OSK_REFL_INITIALLY_DISABLED, T7C,
                       cat({sub("VMAD", vmad_scripts({"T7Ref"})), sub("NAME", pod((u32)STAT)), sub("DATA", floats({9000, 200, 0, 0, 0, 0}))}));
    Bytes t8btn = record("REFR", esm::REC_PERSISTENT, T8BTN, cat({sub("VMAD", vmad_scripts({"T8Button"})), sub("NAME", pod((u32)STAT)), sub("DATA", floats({30000, 0, 0, 0, 0, 0}))}));
    Bytes t8fn = record("REFR", esm::REC_PERSISTENT, T8FN, cat({sub("VMAD", vmad_scripts({"T8Fn"})), sub("NAME", pod((u32)STAT)), sub("DATA", floats({30000, 500, 0, 0, 0, 0}))}));
    Bytes pchildren = group(WCELL, esm::GRP_CELL_CHILDREN, group(WCELL, esm::GRP_CELL_PERSISTENT, cat({boss, chest, marker, child, lever, t7b, t7c, t8btn, t8fn})));
    // T-QUEST7: an exterior cell with its own location, a non-persistent shout trigger in it
    Bytes xcell = record("CELL", 0, XCELL, cat({sub("DATA", pod((u16)0)), sub("XCLC", cat({pod((s32)1), pod((s32)2), pod((u32)0)})), sub("XLCN", pod((u32)LOC))}));
    Bytes fog = record("REFR", 0, T7FOG, cat({sub("NAME", pod((u32)T7ACTI)), sub("DATA", floats({5000, 9000, 0, 0, 0, 0}))}));
    Bytes xchildren = group(XCELL, esm::GRP_CELL_CHILDREN, group(XCELL, esm::GRP_CELL_TEMPORARY, fog));
    Bytes wrld = record("WRLD", 0, 0x3C, cat({sub("EDID", zs("Tamriel")), sub("XLCN", pod((u32)LOC2))}));
    Bytes wgroup = group(label_tag("WRLD"), 0, cat({wrld, group(0x3C, esm::GRP_WORLD_CHILDREN, cat({pcell, pchildren, xcell, xchildren}))}));
    Bytes acti = group(label_tag("ACTI"), 0, record("ACTI", 0, T7ACTI, cat({sub("EDID", zs("Fog")), sub("VMAD", vmad_scripts({"T7ShoutTrigger"}))})));
    Bytes mgef = group(label_tag("MGEF"), 0, record("MGEF", 0, T7MGEF, cat({sub("EDID", zs("Fx")), sub("VMAD", vmad_scripts({"T7Fx"})), sub("DATA", Bytes(152, 0))})));
    Bytes stat = group(label_tag("STAT"), 0, record("STAT", 0, STAT, sub("EDID", zs("Marker"))));
    return cat({tes4(esm::REC_MASTER, {}), glob, kywd, fact, stat, acti, mgef, vtyp, npc, lctn, qust, wgroup});
}

// ---------------------------------------------------------------- fixture
struct Env {
    esm::LoadOrder lo;
    rec::Result rec;
    script::Compiler comp;
    std::vector<u8> index, bind;
    std::map<u32, const script::ClassInfo *> by_id;
    std::vector<u8> vm_mem, qs_mem;
    OskScriptVM *vm = nullptr;
    OskQuestSys *qs = nullptr;
    OskQuestVmUser vmu{};
    std::vector<std::string> objectives;
};
static const void *loader(void *user, u32 name, u64, u32 *size) {
    Env *e = (Env *)user;
    auto it = e->by_id.find(name);
    if (it == e->by_id.end()) return nullptr;
    *size = (u32)it->second->payload.size();
    return it->second->payload.data();
}
static const void *table(Env &e, const char *t) {
    u64 key = rec::table_key(tag(*(const char(*)[5])t));
    for (auto &p : e.rec.payloads) if (p.key == key) return p.bytes.data();
    return nullptr;
}
static void on_objective(void *user, u32, u32 obj, int state, const char *text) {
    char b[160];
    std::snprintf(b, sizeof b, "%u:%d:%s", obj, state, text);
    ((Env *)user)->objectives.push_back(b);
}

static bool setup(Env &e, u32 max_refs = 64) {
    std::string err;
    if (!e.lo.add_bytes("Q.esm", make_plugin(), &err) || !e.lo.build(&err)) { std::printf("esm: %s\n", err.c_str()); return false; }
    rec::Options opt;
    if (!rec::convert_records(e.lo, nullptr, opt, e.rec, &err)) { std::printf("records: %s\n", err.c_str()); return false; }
    for (auto &o : make_scripts()) {
        pexb::Writer w;
        auto bytes = w.build(o);
        auto f = std::make_unique<pex::File>();
        if (!pex::parse(bytes.data(), bytes.size(), *f, &err)) { std::printf("pex %s: %s\n", o.name.c_str(), err.c_str()); return false; }
        e.comp.add(std::move(f));
    }
    if (!e.comp.compile(&err)) { std::printf("compile: %s\n", err.c_str()); return false; }
    script::VmadStats vs;
    e.bind = script::build_bindings(e.lo, e.comp, vs);
    for (auto *c : e.comp.classes()) e.by_id[c->name_id] = c;
    e.index = e.comp.index_payload();  // after VMAD interning
    e.vm_mem.resize(2u << 20);
    OskScriptConfig sc{};
    sc.mem = e.vm_mem.data();
    sc.mem_size = e.vm_mem.size();
    sc.max_instances = 64;
    sc.max_stacks = 8;
    sc.max_strings = 256;
    sc.max_arrays = 16;
    sc.load_class = loader;
    sc.loader_user = &e;
    sc.form_is_a = osk_quest_vm_form_is_a;
    sc.attach_on_demand = osk_quest_vm_attach_on_demand;
    sc.host_user = &e.vmu;
    e.vm = osk_script_vm_create(&sc, e.index.data(), (u32)e.index.size());
    if (!e.vm) return false;
    OskQuestConfig qc;
    osk_quest_default_config(&qc);
    qc.vm = e.vm;
    qc.bindings = e.bind.data();
    qc.tables.qust = table(e, "QUST");
    qc.tables.glob = table(e, "GLOB");
    qc.tables.refl = table(e, "REFL");
    qc.tables.lctn = table(e, "LCTN");
    qc.tables.fdir = table(e, "FDIR");
    qc.tables.xloc = table(e, "XLOC");
    qc.tables.xapr = table(e, "XAPR");
    qc.tables.npc = table(e, "NPC_");
    qc.tables.fact = table(e, "FACT");
    qc.tables.strp = table(e, "STRP");
    qc.max_refs = max_refs;
    qc.max_values = 256;
    qc.hooks.objective = on_objective;
    qc.hooks.user = &e;
    e.qs_mem.resize(osk_quest_sys_mem_size(&qc));
    qc.mem = e.qs_mem.data();
    qc.mem_size = e.qs_mem.size();
    e.qs = osk_quest_sys_create(&qc);
    e.vmu.sys = e.qs;
    return e.qs != nullptr;
}

static void run(Env &e, int frames = 4) { for (int i = 0; i < frames; i++) osk_quest_sys_update(e.qs, 1.f / 60.f, 0); }


// ---------------------------------------------------------------- Q3
static f32 g_live[3];
static int g_live_on;
static int live_pos(void *, u32 ref, f32 pos[3], u32 *world, u32 *cell) {
    if (!g_live_on || ref != ACHR_BOSS) return 0;
    std::memcpy(pos, g_live, 12);
    *world = 0x3C;
    *cell = 0;
    return 1;
}
static u32 traits(void *, u32 ref) { return ref == ACHR_BOSS ? NPC_TRAITS : 0; }

// objective text with <Alias=...> substituted; marker targets (QSTA alias 0 = the boss) from the REFL placement, the
// game's live position, outside the player's space; the HUD quest's targets come first and are flagged active
static void test_q3_objectives(Env &e) {
    OskQuestSys *qs = e.qs;
    char t[128];
    CHECK(osk_quest_objective_text(qs, QUEST, 10, t, sizeof t) && std::strcmp(t, "Defeat Bandit Chief in Test Dungeon") == 0);
    CHECK(!osk_quest_objective_text(qs, QUEST, 11, t, sizeof t) && t[0] == 0);
    CHECK(osk_quest_objective_line(qs, QUEST, 10, t, sizeof t) && std::strcmp(t, "Defeat Bandit Chief in Test Dungeon") == 0);
    CHECK(osk_quest_objective_line(qs, QUEST, 12, t, sizeof t) && std::strcmp(t, "OR Leave Test Dungeon") == 0); // (either will do)
    CHECK(!osk_quest_objective_line(qs, QUEST, 11, t, sizeof t) && t[0] == 0);
    osk_quest_sys_set_player(qs, (const f32[3]){0, 0, 0}, 0x3C, 0);
    OskQuestTarget tg[4];
    CHECK(osk_quest_objective_targets(qs, QUEST, 10, tg, 4) == 1);
    CHECK(tg[0].quest == QUEST && tg[0].objective == 10 && tg[0].alias_ref == ACHR_BOSS && tg[0].world == 0x3C && tg[0].cell == 0);
    CHECK(tg[0].pos[0] == 100.f && tg[0].pos[1] == 200.f && !tg[0].approx && tg[0].in_player_space);
    OskQuestWorldFns wf = {};
    wf.ref_position = live_pos;
    osk_quest_sys_set_world_fns(qs, &wf);
    g_live_on = 1;
    g_live[0] = 1234.f; g_live[1] = -55.f; g_live[2] = 7.f;
    CHECK(osk_quest_objective_targets(qs, QUEST, 10, tg, 4) == 1 && tg[0].pos[0] == 1234.f && tg[0].pos[1] == -55.f);
    g_live_on = 0;
    CHECK(osk_quest_active_targets(qs, tg, 4) == 1 && tg[0].active == 1 && tg[0].quest == QUEST);
    osk_quest_sys_set_player(qs, (const f32[3]){0, 0, 0}, 0x99, 0);  // another worldspace: not in the player's space
    CHECK(osk_quest_objective_targets(qs, QUEST, 10, tg, 4) == 1 && !tg[0].in_player_space);
    osk_quest_sys_set_world_fns(qs, nullptr);
}

static void test_q3(Env &e) {
    OskQuestSys *qs = e.qs;
    OskQuestQ3Stats q3;
    // three-state enable: untouched refs follow their placement, script Disable/Enable is explicit, enable children
    // follow the opposite of an explicit parent state
    CHECK(osk_quest_ref_enable_state(qs, REF_CHEST) == OSK_QREF_DEFAULT);
    CHECK(osk_quest_ref_enable_state(qs, ACHR_BOSS) == OSK_QREF_DISABLED);   // Disable() in the stage 10 fragment
    CHECK(osk_quest_ref_enable_state(qs, REF_MARKER) == OSK_QREF_DISABLED);  // linked ref disabled
    CHECK(osk_quest_ref_enable_state(qs, REF_CHILD) == OSK_QREF_ENABLED);    // opposite of its parent
    {
        RefState *r = osk_q_ref(qs, REF_MARKER, 0);
        CHECK(r != nullptr);
        if (r) r->flags = (r->flags & ~RS_DISABLED) | RS_DISABLED_SET;  // Enable()
        CHECK(osk_quest_ref_enable_state(qs, REF_MARKER) == OSK_QREF_ENABLED);
        CHECK(osk_quest_ref_enable_state(qs, REF_CHILD) == OSK_QREF_DISABLED);
    }
    // MoveTo / PlaceAtMe positions
    f32 p[3], rot[3];
    u32 w = 0, c = 0;
    CHECK(!osk_quest_ref_moved(qs, REF_CHEST, p, rot, &w, &c));
    u32 placed = osk_q_place(qs, STAT, REF_MARKER);
    CHECK(placed && osk_quest_ref_moved(qs, placed, p, rot, &w, &c) && p[0] == 300.f && p[1] == 200.f && w == 0x3C && c == 0);
    {   // somebody a script had put down goes on with his day: he is no longer kept to that place; what a script made is
        RefState *r = osk_q_ref(qs, ACHR_BOSS, 1);
        r->flags |= RS_MOVED;
        CHECK(osk_quest_ref_moved(qs, ACHR_BOSS, p, rot, &w, &c));
        osk_quest_ref_went_on(qs, ACHR_BOSS);
        CHECK(!osk_quest_ref_moved(qs, ACHR_BOSS, p, rot, &w, &c));
        osk_quest_ref_went_on(qs, placed);
        CHECK(osk_quest_ref_moved(qs, placed, p, rot, &w, &c));
    }

    // kills: dead flag, GetDeadCount, KILL story event, counted once
    osk_quest_q3_stats(qs, &q3);
    u32 kills0 = q3.kills;
    osk_quest_actor_combat_state(qs, 0xF00077, ACHR_BOSS, 1);            // somebody far off, tracked by nothing, fights it (MQ305)
    CHECK(osk_quest_actor_killed(qs, ACHR_BOSS, OSK_PLAYER_REF) == 0);  // no KILL story node in this plugin
    CHECK(osk_quest_combat_target(qs, 0xF00077) == 0);
    const RefState *br = osk_q_ref(qs, ACHR_BOSS, 0);
    CHECK(br && (br->flags & RS_DEAD));
    const u32 *dc = osk_q_kv(qs, KV_ITEM, 0xDEADu, NPC, 0);
    CHECK(dc && *dc == 1);
    CHECK(osk_quest_actor_killed(qs, ACHR_BOSS, OSK_PLAYER_REF) == 0);  // already dead: nothing
    osk_quest_q3_stats(qs, &q3);
    CHECK(q3.kills == kills0 + 1 && q3.kill_events == kills0 + 1 && dc && *dc == 1);

    // GetIsVoiceType & co. use the game's traits NPC_ (leveled / templated actors) before the REFL base
    CHECK(osk_quest_voice_type(qs, ACHR_BOSS) == 0);  // BanditChief has no VTCK
    OskQuestWorldFns wf = {};
    wf.actor_traits_npc = traits;
    osk_quest_sys_set_world_fns(qs, &wf);
    CHECK(osk_quest_voice_type(qs, ACHR_BOSS) == VTYP_A);
    osk_quest_sys_set_world_fns(qs, nullptr);

    // clock: GameHour/GameDaysPassed/GameDay/Month/Year follow the game clock (day 0 = the GLOB record date)
    double days = 0.5;
    CHECK(osk_quest_sys_sync_clock(qs, &days) == 0);
    CHECK(osk_quest_global(qs, G_HOUR) == 12.f && osk_quest_global(qs, G_DAYS) == 0.5f);
    CHECK(osk_quest_global(qs, G_DAY) == 17.f && osk_quest_global(qs, G_MONTH) == 7.f && osk_quest_global(qs, G_YEAR) == 201.f);
    days = 15.25;  // 17 Last Seed + 15 days = 1 Hearthfire
    CHECK(osk_quest_sys_sync_clock(qs, &days) == 0 && days == 15.25);
    CHECK(osk_quest_global(qs, G_HOUR) == 6.f && osk_quest_global(qs, G_DAY) == 1.f && osk_quest_global(qs, G_MONTH) == 8.f);
    days = 365.0;  // one (non-leap) year later
    CHECK(osk_quest_sys_sync_clock(qs, &days) == 0);
    CHECK(osk_quest_global(qs, G_DAY) == 17.f && osk_quest_global(qs, G_MONTH) == 7.f && osk_quest_global(qs, G_YEAR) == 202.f);
    // a script sets GameHour: the game clock follows (same day, new hour)
    osk_quest_set_global(qs, G_HOUR, 20.f);
    days = 365.01;
    CHECK(osk_quest_sys_sync_clock(qs, &days) == 1);
    CHECK(std::fabs(days - (365.0 + 20.0 / 24.0)) < 1e-6);
    CHECK(osk_quest_sys_sync_clock(qs, &days) == 0);  // no new write
    // a script sets GameDaysPassed
    osk_quest_set_global(qs, G_DAYS, 400.25f);
    CHECK(osk_quest_sys_sync_clock(qs, &days) == 1 && std::fabs(days - 400.25) < 1e-4);
    // once the game drives the clock the quest system no longer advances it by itself
    double gd = osk_quest_game_days(qs);
    run(e, 60);
    CHECK(osk_quest_game_days(qs) == gd);
    osk_quest_q3_stats(qs, &q3);
    CHECK(q3.clock_syncs == 6 && q3.clock_script_writes == 2);

    // load: globals not in the save return to their record values, the VM is reset (no instances, threads or
    // timers from before the load survive), and a loaded clock is not mistaken for a script write
    osk_quest_set_global(qs, GLOBV, 5.f);  // record value: not written to the save
    std::vector<u8> buf(1 << 20);
    u32 n = osk_quest_save(qs, buf.data(), (u32)buf.size());
    CHECK(n > 0);
    OskScriptStats s0, s1;
    osk_script_stats(e.vm, &s0);
    osk_quest_set_global(qs, GLOBV, 42.f);
    osk_quest_start(qs, QUEST);  // starting attaches/creates script state that is not in the save
    run(e);
    osk_quest_q3_stats(qs, &q3);
    u32 loads0 = q3.loads, resets0 = q3.vm_resets;
    CHECK(osk_quest_load(qs, buf.data(), n) == OSK_OK);
    CHECK(osk_quest_global(qs, GLOBV) == 5.f);
    CHECK(!osk_quest_is_running(qs, QUEST));
    osk_script_stats(e.vm, &s1);
    CHECK(s1.instances == s0.instances && s1.stacks_live == s0.stacks_live);
    osk_quest_q3_stats(qs, &q3);
    CHECK(q3.loads == loads0 + 1 && q3.vm_resets == resets0 + 1);
    CHECK(std::fabs(osk_quest_global(qs, G_DAYS) - 400.25f) < 1e-3);
    CHECK(osk_quest_sys_sync_clock(qs, &days) == 0);
    // the dead flag and the explicit enable states come back with the save
    br = osk_q_ref(qs, ACHR_BOSS, 0);
    CHECK(br && (br->flags & RS_DEAD) && osk_quest_ref_enable_state(qs, REF_MARKER) == OSK_QREF_ENABLED);
}

// ---------------------------------------------------------------- tests
static void test_tables(Env &e) {
    const void *qt = table(e, "QUST");
    CHECK(qt != nullptr);
    const OskRecQust *q = (const OskRecQust *)osk_rec_find(qt, QUEST);
    CHECK(q && q->stages.count == 3 && q->objectives.count == 2 && q->aliases.count == 4 && q->targets.count == 1);
    CHECK(q && (q->flags & OSK_QUST_F_START_GAME_ENABLED) && q->priority == 50 && q->type == 6);
    if (!q) return;
    const OskRecQuestStage *sg = (const OskRecQuestStage *)osk_rec_list(qt, q->stages, 4);
    CHECK(sg[0].index == 0 && (sg[0].flags & OSK_QSTAGE_F_START_UP) && sg[1].index == 10 && sg[2].index == 20);
    const OskRecQuestLog *lg = (const OskRecQuestLog *)osk_rec_list(qt, q->logs, 4);
    CHECK(q->logs.count == 3 && lg[2].flags == OSK_QLOG_F_COMPLETE_QUEST && lg[1].text != 0);
    const OskRecQuestAlias *a = (const OskRecQuestAlias *)osk_rec_list(qt, q->aliases, 16);
    CHECK(a[0].fill == OSK_QFILL_UNIQUE_ACTOR && a[0].resolved == ACHR_BOSS);
    CHECK(a[1].fill == OSK_QFILL_FORCED_REF && a[1].resolved == REF_CHEST);
    CHECK(a[2].kind == OSK_QALIAS_LOC && a[2].fill == OSK_QFILL_SPECIFIC_LOC && a[2].resolved == LOC);
    CHECK(a[3].fill == OSK_QFILL_LOC_ALIAS_REF && a[3].resolved == REF_MARKER);
    const OskRecGlob *g = (const OskRecGlob *)osk_rec_find(table(e, "GLOB"), GLOBV);
    CHECK(g && g->type == 's' && g->value == 5.f && !(g->flags & OSK_GLOB_F_CONSTANT));
    const OskRecGlob *gc = (const OskRecGlob *)osk_rec_find(table(e, "GLOB"), GLOBC);
    CHECK(gc && (gc->flags & OSK_GLOB_F_CONSTANT));
    const OskRecRefLoc *boss = (const OskRecRefLoc *)osk_rec_find(table(e, "REFL"), ACHR_BOSS);
    CHECK(boss && boss->base == NPC && (boss->flags & OSK_REFL_ACTOR) && boss->world == 0x3C && boss->linked.count == 1);
    const OskRecRefLoc *child = (const OskRecRefLoc *)osk_rec_find(table(e, "REFL"), REF_CHILD);
    CHECK(child && child->enable_parent == REF_MARKER && child->enable_flags == 1);
}

static void test_runtime(Env &e) {
    OskQuestSys *qs = e.qs;
    CHECK(!osk_quest_is_running(qs, QUEST));
    char held[64];
    osk_quest_subst_text(qs, QUEST, 0, "<Alias=Boss>", held, sizeof held); // nobody in it and none kept: whom the record names
    CHECK(!osk_quest_alias_ref(qs, QUEST, 0) && !std::strcmp(held, "Bandit Chief"));
    CHECK(osk_quest_sys_start_game(qs, 0) == 1);
    CHECK(osk_quest_is_running(qs, QUEST));
    CHECK(osk_quest_alias_ref(qs, QUEST, 0) == ACHR_BOSS && osk_quest_alias_ref(qs, QUEST, 3) == REF_MARKER);
    CHECK(osk_quest_alias_ref(qs, QUEST, 2) == LOC);
    CHECK(osk_quest_stage_done(qs, QUEST, 0) && osk_quest_get_stage(qs, QUEST) == 0);
    run(e);
    CHECK(osk_quest_objective_state(qs, QUEST, 10) == OSK_QOBJ_DISPLAYED);
    char hud[128];
    u32 hq = 0;
    CHECK(osk_quest_active_objective(qs, hud, sizeof hud, &hq) && hq == QUEST);
    CHECK(std::strcmp(hud, "Defeat Bandit Chief in Test Dungeon") == 0);
    if (std::strcmp(hud, "Defeat Bandit Chief in Test Dungeon")) std::printf("  hud = '%s'\n", hud);
    test_q3_objectives(e);
    // enable parent: child is the opposite of the marker (marker enabled -> child disabled)
    CHECK(!osk_quest_ref_disabled(qs, REF_MARKER) && osk_quest_ref_disabled(qs, REF_CHILD));
    CHECK(osk_quest_global(qs, GLOBV) == 5.f);
    // stage 10 fragment: natives on aliases, globals, factions, actor values, linked refs; cascades to stage 20
    CHECK(osk_quest_set_stage(qs, QUEST, 10));
    run(e);
    CHECK(osk_quest_ref_disabled(qs, ACHR_BOSS));
    CHECK(osk_quest_ref_disabled(qs, REF_MARKER) && !osk_quest_ref_disabled(qs, REF_CHILD)); /* linked ref disabled */
    CHECK(osk_quest_global(qs, GLOBV) == 7.f);
    CHECK(osk_quest_stage_done(qs, QUEST, 20) && osk_quest_get_stage(qs, QUEST) == 20);
    CHECK(osk_quest_objective_state(qs, QUEST, 10) == (OSK_QOBJ_DISPLAYED | OSK_QOBJ_COMPLETED));
    CHECK(osk_quest_is_completed(qs, QUEST));
    CHECK(!osk_quest_active_objective(qs, hud, sizeof hud, &hq));
    CHECK(e.objectives.size() == 2 && e.objectives[0].rfind("10:1:", 0) == 0 && e.objectives[1].rfind("10:2:", 0) == 0);
    // repeated stage refused (no ALLOW_REPEATED_STAGES), unknown stage refused
    CHECK(!osk_quest_set_stage(qs, QUEST, 10));
    CHECK(!osk_quest_set_stage(qs, QUEST, 15));
    // constant globals are read-only
    osk_quest_set_global(qs, GLOBC, 9.f);
    CHECK(osk_quest_global(qs, GLOBC) == 1.5f);
    OskScriptStats st;
    osk_script_stats(e.vm, &st);
    CHECK(st.errors == 0);
    CHECK(st.unbound_native_calls == 0);

    // save -> mutate -> load restores
    std::vector<u8> buf(1 << 20);
    u32 n = osk_quest_save(qs, buf.data(), (u32)buf.size());
    CHECK(n > 0);
    osk_quest_set_global(qs, GLOBV, 99.f);
    osk_quest_stop(qs, QUEST);
    for (int i = 0; i < 130; i++) osk_quest_sys_update(qs, 0.05f, 0); // its aliases let go, the journal still names who was in them
    char was[64];
    osk_quest_subst_text(qs, QUEST, 0, "<Alias=Boss>", was, sizeof was);
    CHECK(!osk_quest_alias_ref(qs, QUEST, 0) && !std::strcmp(was, "Bandit Chief"));
    osk_quest_alias_force(qs, QUEST, 1, 0);
    CHECK(!osk_quest_is_running(qs, QUEST) && osk_quest_global(qs, GLOBV) == 99.f);
    CHECK(osk_quest_load(qs, buf.data(), n) == OSK_OK);
    CHECK(osk_quest_is_running(qs, QUEST) && osk_quest_global(qs, GLOBV) == 7.f);
    CHECK(osk_quest_get_stage(qs, QUEST) == 20 && osk_quest_stage_done(qs, QUEST, 10));
    CHECK(osk_quest_alias_ref(qs, QUEST, 1) == REF_CHEST);
    CHECK(osk_quest_ref_disabled(qs, ACHR_BOSS));
    CHECK(osk_quest_objective_state(qs, QUEST, 10) == (OSK_QOBJ_DISPLAYED | OSK_QOBJ_COMPLETED));
    CHECK(osk_quest_load(qs, buf.data(), 12) != OSK_OK);

    // Is3DLoaded semantics: loaded when within the detail radius of the player in the same world
    osk_quest_sys_set_player(qs, (const f32[3]){0, 0, 0}, 0x3C, 0);
    f32 p[3];
    u32 w = 0, c = 0;
    CHECK(osk_quest_ref_position(qs, REF_CHEST, p, &w, &c) && w == 0x3C && p[0] == 4096.f * 5);
    { // an alias with a script hears of the load of what a script made as well (the prisoners of a war fort, CWMission04), and only near it
        const u32 made = osk_quest_spawn(qs, NPC_WOLF, (const f32[3]){20000.f, 0, 0}, 0, 0);
        CHECK(made != 0);
        osk_quest_alias_force(qs, QUEST, 1, made);
        const void *pkai0 = qs->t.pkai; // nobody's AI runs without packages, and the load pass runs with it
        OskRecTableHeader none;
        std::memcpy(&none, table(e, "NPC_"), sizeof none);
        none.count = 0;
        qs->t.pkai = &none;
        for (int i = 0; i < 120; i++) osk_quest_sys_update(qs, 0.05f, 0);
        OskQuestAiStats a0, a1;
        osk_quest_ai_stats(qs, &a0);
        osk_quest_sys_set_player(qs, (const f32[3]){19900.f, 0, 0}, 0x3C, 0);
        for (int i = 0; i < 120; i++) osk_quest_sys_update(qs, 0.05f, 0);
        osk_quest_ai_stats(qs, &a1);
        CHECK(a1.load_events == a0.load_events + 1);
        { // who fights the player: without a game whoever is hostile and near; in one that is for the app, by who notices him
          // (Helgen's soldiers came for him from two rooms away the moment they were switched on, 1.1)
            const u32 wolf = osk_quest_spawn(qs, NPC_WOLF, (const f32[3]){19800.f, 0, 0}, 0, 0);
            CHECK(wolf != 0);
            auto near_it = [&](int on) {
                osk_quest_game_fights(qs, on);
                for (int i = 0; i < 40; i++) qs->ai_ref[0] = qs->ai[0].ref = wolf, qs->ai[0].eval_t = 0.f, osk_quest_sys_update(qs, 0.05f, 0);
                qs->ai_ref[0] = qs->ai[0].ref = 0;
            };
            near_it(1);
            CHECK(!osk_quest_combat_target(qs, wolf));
            near_it(0);
            CHECK(osk_quest_combat_target(qs, wolf) == OSK_PLAYER_REF);
            osk_quest_game_fights(qs, 1); // a save keeps a fight; one of 1.1, which does not say how it began, does not
            const u32 by_script = 0x00FACE21; // (nobody's enemy but for the script that set it on him)
            osk_quest_start_combat(qs, by_script, OSK_PLAYER_REF);
            const u32 wn = osk_quest_save(qs, buf.data(), (u32)buf.size());
            CHECK(wn && osk_quest_load(qs, buf.data(), wn) == OSK_OK && osk_quest_combat_target(qs, wolf) == OSK_PLAYER_REF);
            const auto tag = std::search(buf.begin(), buf.begin() + wn, "FGTS", "FGTS" + 4);
            CHECK(tag != buf.begin() + wn);
            if (tag != buf.begin() + wn) *tag = 'f';
            CHECK(osk_quest_load(qs, buf.data(), wn) == OSK_OK && !osk_quest_combat_target(qs, wolf));
            CHECK(osk_quest_combat_target(qs, by_script) == OSK_PLAYER_REF);
            osk_quest_stop_combat(qs, by_script);
            osk_quest_game_fights(qs, 0);
            for (int i = 0; i < 120; i++) osk_quest_sys_update(qs, 0.05f, 0);
            osk_quest_ai_stats(qs, &a1);
        }
        osk_quest_sys_set_player(qs, (const f32[3]){0, 0, 0}, 0x3C, 0);
        for (int i = 0; i < 120; i++) osk_quest_sys_update(qs, 0.05f, 0);
        osk_quest_ai_stats(qs, &a0);
        CHECK(a0.unload_events == a1.unload_events + 1);
        osk_quest_alias_force(qs, QUEST, 1, REF_CHEST);
        qs->t.pkai = pkai0;
    }
    // Stop clears aliases, after a moment: the last fragments still use them (T-QUEST8)
    const u32 fill0 = osk_quest_alias_ref(qs, QUEST, 0);
    osk_quest_stop(qs, QUEST);
    CHECK(osk_quest_alias_ref(qs, QUEST, 0) == fill0);
    for (int i = 0; i < 64; i++) osk_quest_sys_update(qs, 0.1f, 1000);
    CHECK(osk_quest_alias_ref(qs, QUEST, 0) == 0);
}

// T-CHARS4: who attacks the player on sight (osk_quest_actor_hostile_as with the NPC_ the game picked for it)
static void test_hostility(Env &e) {
    const u32 ref = 0x00FACE01;  // its own record gives nothing (a levelled one): the NPC_ picked does
    CHECK(osk_quest_actor_hostile_as(e.qs, ACHR_BOSS, NPC_WOLF) == osk_quest_actor_hostile(e.qs, ACHR_BOSS)); // it has its own
    CHECK(osk_quest_actor_hostile_as(e.qs, ref, NPC_WOLF) == 1);       // territorial predator
    CHECK(osk_quest_actor_hostile_as(e.qs, ref, NPC_DEER) == 0);       // cowardly: flees, never attacks
    CHECK(osk_quest_actor_hostile_as(e.qs, ref, NPC_RAIDER) == 1);     // Very Aggressive
    CHECK(osk_quest_actor_hostile_as(e.qs, ref, NPC_TPL_WOLF) == 1);   // AI data from the template (flag 0x10)
    CHECK(osk_quest_actor_hostile_as(e.qs, ref, NPC_TPL_STATS) == 0);  // template for stats only: own AI (Unaggressive)
    CHECK(osk_quest_actor_hostile_as(e.qs, ref, NPC_TRAITS) == 0);     // no AIDT
    CHECK(osk_quest_actor_hostile_as(e.qs, 0x14, NPC_WOLF) == 0);      // never the player

    // Who obeys somebody is on that one's side, whatever its own record makes of people (a conjured wolf is a predator)
    const u32 foe = 0x00FACE02, third = 0x00FACE03;
    osk_quest_set_commander(e.qs, ref, OSK_PLAYER_REF);
    CHECK(osk_quest_commander(e.qs, ref) == OSK_PLAYER_REF);
    CHECK(osk_quest_actor_hostile_as(e.qs, ref, NPC_WOLF) == 0);
    CHECK(osk_quest_actor_friend(e.qs, ref) == 2);                     // struck by its master: never minds
    osk_quest_actor_combat_state(e.qs, ref, OSK_PLAYER_REF, 1);        // not even a fight begun in error sets it on him
    CHECK(osk_quest_actor_hostile_as(e.qs, ref, NPC_WOLF) == 0);
    osk_quest_actor_combat_state(e.qs, ref, 0, 0);
    CHECK(osk_quest_actors_hostile(e.qs, ref, NPC_WOLF, foe, NPC_RAIDER) == 1);   // the player's enemy is its enemy
    CHECK(osk_quest_actors_hostile(e.qs, foe, NPC_RAIDER, ref, NPC_WOLF) == 1);   // ... and the other way about
    CHECK(osk_quest_actors_hostile(e.qs, ref, NPC_WOLF, foe, NPC_DEER) == 0);     // it leaves in peace who does him nothing
    osk_quest_set_commander(e.qs, third, ref);                         // what it commands in turn is the player's too
    CHECK(osk_quest_actor_hostile_as(e.qs, third, NPC_RAIDER) == 0);
    CHECK(osk_quest_actors_hostile(e.qs, third, NPC_RAIDER, ref, NPC_WOLF) == 0); // one side: no fights among them
    { // a brawl (DGIntimidateQuest's aliases): fists only, and the player's own people stay out of it
        OskQuestSys *qs = e.qs;
        const int qi = osk_q_index(qs, QUEST);
        const u32 slot = qs->qrows[qi].aliases.first, was_n = qs->nqafc, was = qs->alias_fill[slot];
        const u8 was_f = qs->qstate[qi].flags;
        CHECK(!osk_quest_brawls(qs, foe) && qi >= 0 && was_n < OSK_Q_QAFC);
        qs->qafc[was_n].faction = FACT_BRAWL, qs->qafc[was_n].slot = slot, qs->qafc[was_n].qi = (u32)qi, qs->nqafc++;
        qs->alias_fill[slot] = foe, qs->alias_gen++;
        qs->qstate[qi].flags &= (u8)~QS_RUNNING;
        CHECK(!osk_quest_brawls(qs, foe));                             // (the quest does not run)
        qs->qstate[qi].flags |= QS_RUNNING;
        CHECK(osk_quest_brawls(qs, foe) && !osk_quest_brawls(qs, ref) && !osk_quest_brawls(qs, OSK_PLAYER_REF));
        *osk_q_kv(qs, KV_FACTION, foe, FACT_BRAWL, 1) = 999u;           // a script takes him out of what the alias gave him (RemoveFromFaction) ...
        CHECK(!osk_quest_brawls(qs, foe) && osk_q_faction_rank(qs, foe, FACT_BRAWL) < 0);
        osk_q_alias_joins(qs, slot, foe);                              // ... until he fills it anew
        CHECK(osk_quest_brawls(qs, foe));
        osk_quest_actor_combat_state(qs, foe, OSK_PLAYER_REF, 1);
        CHECK(osk_quest_actors_hostile(qs, ref, NPC_WOLF, foe, NPC_DEER) == 0); // it was 1: a carriage driver helped to kill Hofgrir
        qs->nqafc = was_n, qs->alias_gen++;
        CHECK(!osk_quest_brawls(qs, foe) && osk_quest_actors_hostile(qs, ref, NPC_WOLF, foe, NPC_DEER) == 1); // a real fight is its own too
        osk_quest_actor_combat_state(qs, foe, 0, 0);
        qs->alias_fill[slot] = was, qs->qstate[qi].flags = was_f, qs->alias_gen++;
    }
    { // StartCombat on one after the other: it is all of theirs (Rikke, set on the player, Ulfric and Galmar), until StopCombat
        OskQuestSys *qs = e.qs;
        const u32 general = 0x00FACE11, galmar = 0x00FACE12;
        osk_quest_start_combat(qs, general, OSK_PLAYER_REF);
        osk_quest_start_combat(qs, general, galmar);
        CHECK(osk_quest_combat_target(qs, general) == galmar);
        CHECK(osk_quest_actors_hostile(qs, general, NPC_DEER, galmar, NPC_DEER) == 1 && osk_quest_actors_hostile(qs, galmar, NPC_DEER, general, NPC_DEER) == 1);
        CHECK(osk_quest_actor_hostile_as(qs, general, NPC_DEER) != 0);  // (the one before is not let off)
        osk_quest_start_combat(qs, general, OSK_PLAYER_REF);
        CHECK(osk_quest_combat_target(qs, general) == OSK_PLAYER_REF && osk_quest_actors_hostile(qs, general, NPC_DEER, galmar, NPC_DEER) == 1);
        osk_quest_stop_combat(qs, general);
        CHECK(!osk_quest_combat_target(qs, general) && osk_quest_actor_hostile_as(qs, general, NPC_DEER) == 0);
        CHECK(osk_quest_actors_hostile(qs, general, NPC_DEER, galmar, NPC_DEER) == 0);
    }
    { // both armies of a siege are given a faction that is the player's enemy: his own side, his ally, leaves him in peace all the same
        OskQuestSys *qs = e.qs;
        const int qi = osk_q_index(qs, QUEST);
        const u32 slot = qs->qrows[qi].aliases.first, was_n = qs->nqafc, was = qs->alias_fill[slot], soldier = 0x00FACE04, enemy = 0x00FAC001, legion = 0x00FAC002;
        const u8 was_f = qs->qstate[qi].flags;
        *osk_q_kv(qs, KV_FACTION, OSK_PLAYER_REF, OSK_PLAYER_FACTION, 1) = 1000u; // (rank 0)
        CHECK(osk_q_faction_rank(qs, OSK_PLAYER_REF, OSK_PLAYER_FACTION) == 0 && was_n + 2 <= OSK_Q_QAFC);
        for (u32 k = 0; k < 2; k++) qs->qafc[was_n + k].faction = k ? legion : enemy, qs->qafc[was_n + k].slot = slot, qs->qafc[was_n + k].qi = (u32)qi;
        qs->alias_fill[slot] = soldier, qs->qstate[qi].flags |= QS_RUNNING;
        *osk_q_kv(qs, KV_REACTION, enemy, OSK_PLAYER_FACTION, 1) = 1 + 1;  // (enemy)
        *osk_q_kv(qs, KV_REACTION, legion, OSK_PLAYER_FACTION, 1) = 2 + 1; // (ally)
        qs->nqafc = was_n + 1, qs->alias_gen++;
        CHECK(osk_quest_actor_hostile_as(qs, soldier, NPC_RAIDER) == 1 && osk_quest_actor_friend(qs, soldier) == 0);
        CHECK(osk_q_actor_relation(qs, soldier, OSK_PLAYER_REF) == 1);
        qs->nqafc = was_n + 2, qs->alias_gen++;
        CHECK(osk_quest_actor_hostile_as(qs, soldier, NPC_RAIDER) == 0);
        CHECK(osk_q_actor_relation(qs, soldier, OSK_PLAYER_REF) == 2);
        qs->nqafc = was_n, qs->alias_gen++; // and in factions a script put him in (AddToFaction), until it takes him out again
        CHECK(osk_q_actor_relation(qs, soldier, OSK_PLAYER_REF) == 0);
        *osk_q_kv(qs, KV_FACTION, soldier, enemy, 1) = 1000u;
        CHECK(osk_q_actor_relation(qs, soldier, OSK_PLAYER_REF) == 1 && osk_quest_actor_hostile_as(qs, soldier, NPC_RAIDER) == 1);
        *osk_q_kv(qs, KV_FACTION, soldier, legion, 1) = 1000u;
        CHECK(osk_q_actor_relation(qs, soldier, OSK_PLAYER_REF) == 2 && osk_quest_actor_hostile_as(qs, soldier, NPC_RAIDER) == 0);
        *osk_q_kv(qs, KV_FACTION, soldier, legion, 1) = 999u;
        CHECK(osk_q_actor_relation(qs, soldier, OSK_PLAYER_REF) == 1);
        osk_q_kv_remove(qs, KV_FACTION, soldier, enemy), osk_q_kv_remove(qs, KV_FACTION, soldier, legion);
        osk_q_kv_remove(qs, KV_REACTION, enemy, OSK_PLAYER_FACTION), osk_q_kv_remove(qs, KV_REACTION, legion, OSK_PLAYER_FACTION);
        osk_q_kv_remove(qs, KV_FACTION, OSK_PLAYER_REF, OSK_PLAYER_FACTION);
        qs->nqafc = was_n, qs->alias_fill[slot] = was, qs->qstate[qi].flags = was_f, qs->alias_gen++;
    }
    CHECK(osk_quest_release_commanded(e.qs, OSK_PLAYER_REF) == 1);
    CHECK(osk_quest_actor_hostile_as(e.qs, ref, NPC_WOLF) == 1);       // free: a wild wolf again
    osk_quest_set_commander(e.qs, ref, third);                         // (a ring: nobody obeys itself round a corner)
    CHECK(osk_quest_commander(e.qs, ref) == 0);
    osk_quest_set_commander(e.qs, third, 0);
    CHECK(osk_quest_commander(e.qs, third) == 0);
    CHECK(osk_quest_actor_hostile_as(e.qs, third, NPC_RAIDER) == 1);
}

// ---------------------------------------------------------------- T-QUEST5
// A synthetic OSKR table: header, ascending keys, rows (no lists).
template <class Row> static std::vector<u8> oskr_table(u32 fourcc, const std::vector<std::pair<u32, Row>> &rows) {
    size_t n = rows.size(), keys = 64, rowo = 64 + 4 * n;
    rowo = (rowo + 15) & ~(size_t)15;
    std::vector<u8> b(rowo + n * sizeof(Row) + 16, 0);
    OskRecTableHeader h{};
    h.magic = OSK_RECORDS_MAGIC;
    h.version = OSK_RECORDS_VERSION;
    h.rec_type = fourcc;
    h.count = (u32)n;
    h.row_size = sizeof(Row);
    h.keys_offset = (u32)keys;
    h.rows_offset = (u32)rowo;
    h.lists_offset = (u32)(rowo + n * sizeof(Row));
    std::memcpy(b.data(), &h, sizeof h);
    for (size_t i = 0; i < n; i++) {
        std::memcpy(b.data() + keys + 4 * i, &rows[i].first, 4);
        std::memcpy(b.data() + rowo + i * sizeof(Row), &rows[i].second, sizeof(Row));
    }
    return b;
}
static OskRecDoor door(u32 w, u32 c, f32 x, u32 dw, u32 dc) {
    OskRecDoor d{};
    d.world = w, d.cell = c, d.pos[0] = x, d.dest_world = dw, d.dest_cell = dc;
    return d;
}
// Door routing over several hops: porch worldspace -> city -> Tamriel -> mountain interior (MQ105: Dragonsreach's
// porch to High Hrothgar). The old one-hop lookup had no door from an exterior without a door straight into the
// target, and from an interior took the nearest exit (a dead-end room here).
static void test_q5_doors(Env &e) {
    enum : u32 { W1 = 0x1001, W2 = 0x1002, W3 = 0x1003, C1 = 0x2001, C2 = 0x2002, C3 = 0x2003 };
    static std::vector<u8> t = oskr_table<OskRecDoor>(OSK_FOURCC('D', 'O', 'O', 'R'), {
        {0x100, door(W1, 0, 10.f, 0, C2)},   // nearest door from the porch: a dead-end room
        {0x101, door(W1, 0, 200.f, W2, 0)},
        {0x102, door(W2, 0, 0.f, W1, 0)},
        {0x103, door(W2, 0, 300.f, W3, 0)},
        {0x104, door(W3, 0, 0.f, W2, 0)},
        {0x105, door(W3, 0, 900.f, 0, C1)},
        {0x106, door(0, C1, 0.f, W3, 0)},
        {0x107, door(0, C2, 0.f, W1, 0)},
        {0x108, door(W3, 0, 5000.f, 0, C1)}, // a farther door into the same interior
    });
    const void *old = e.qs->t.door;
    e.qs->t.door = t.data();
    const f32 o[3] = {0, 0, 0};
    CHECK(osk_quest_door_route(e.qs, W1, 0, o, 0, C1, nullptr, nullptr, nullptr, nullptr) == 0x101);
    CHECK(osk_quest_door_route(e.qs, W2, 0, o, 0, C1, nullptr, nullptr, nullptr, nullptr) == 0x103);
    CHECK(osk_quest_door_route(e.qs, W3, 0, o, 0, C1, nullptr, nullptr, nullptr, nullptr) == 0x105);
    CHECK(osk_quest_door_route(e.qs, 0, C2, o, 0, C1, nullptr, nullptr, nullptr, nullptr) == 0x107);
    CHECK(osk_quest_door_route(e.qs, W3, 0, o, W1, 0, nullptr, nullptr, nullptr, nullptr) == 0x104);
    CHECK(osk_quest_door_route(e.qs, W1, 0, o, 0, C3, nullptr, nullptr, nullptr, nullptr) == 0);     // unreachable
    CHECK(osk_quest_door_route(e.qs, 0, C1, o, 0, C3, nullptr, nullptr, nullptr, nullptr) == 0x106); // interior: out
    e.qs->t.door = old;
    // Riften's jail cell in the Ratway: its PrisonMarker (DOOR 00000004) leads to Riften too, but only the jail uses it
    static std::vector<u8> jail = oskr_table<OskRecDoor>(OSK_FOURCC('D', 'O', 'O', 'R'), {
        {0x109, door(0, C3, 0.f, W1, 0)},   // the prison marker, right there
        {0x10A, door(0, C3, 500.f, W1, 0)}, // the Ratway's real way out
    });
    OskRecRefLoc mark{};
    mark.base = 0x00000004u, mark.cell = C3;
    static std::vector<u8> refl = oskr_table<OskRecRefLoc>(OSK_FOURCC('R', 'E', 'F', 'L'), {{0x109, mark}});
    const void *old_refl = e.qs->t.refl;
    e.qs->t.door = jail.data();
    e.qs->t.refl = refl.data();
    CHECK(osk_quest_door_route(e.qs, 0, C3, o, W1, 0, nullptr, nullptr, nullptr, nullptr) == 0x10A);
    e.qs->t.refl = old_refl;
    e.qs->t.door = old;
}
// issue #16: an unnamed NPC_ shows its template's name; a template that is a levelled list (no NPC_ row) is the game's to
// resolve (traits world fn).
static u32 traits_named(void *, u32 ref) { return ref == 0xF00012 ? 0x5011 : 0; }
static void test_template_names(Env &e) {
    const OskRecNpc *named = (const OskRecNpc *)osk_rec_find(e.qs->t.npc, NPC);
    CHECK(named && named->name);
    if (!named) return;
    OskRecNpc top{}, mid{}, leaf{}, levelled{};
    top.name = named->name;
    mid.template_form = 0x5010, leaf.template_form = 0x5011, levelled.template_form = 0x50FF;
    static std::vector<u8> t = oskr_table<OskRecNpc>(OSK_FOURCC('N', 'P', 'C', '_'), {{0x5010, top}, {0x5011, mid}, {0x5012, leaf}, {0x5013, levelled}});
    const void *old = e.qs->t.npc;
    e.qs->t.npc = t.data();
    const u32 refs[3] = {0xF00011, 0xF00012, 0xF00013}, base[3] = {0x5012, 0x5013, 0x5013};
    for (int i = 0; i < 3; i++)
        if (RefState *r = osk_q_ref(e.qs, refs[i], 1)) r->flags |= RS_DYNAMIC, r->base = base[i];
    CHECK(!std::strcmp(osk_quest_ref_name(e.qs, refs[0]), "Bandit Chief"));
    CHECK(!*osk_quest_ref_name(e.qs, refs[1]));
    OskQuestWorldFns wf = {};
    wf.actor_traits_npc = traits_named;
    osk_quest_sys_set_world_fns(e.qs, &wf);
    CHECK(!std::strcmp(osk_quest_ref_name(e.qs, refs[1]), "Bandit Chief"));
    CHECK(!*osk_quest_ref_name(e.qs, refs[2]));
    osk_quest_sys_set_world_fns(e.qs, nullptr);
    e.qs->t.npc = old;
}
// Template parts (ACBS TPLT flags): AI data from the "use AI data" (0x10) template, not "use stats" (0x2); a hostile
// AI template makes the actor hostile to the player.
static void test_q5_templates(Env &e) {
    OskRecNpc a{}, b{}, c{};
    a.template_form = 0x5001, a.template_flags = OSK_TPL_AI_DATA | OSK_TPL_FACTIONS, a.ai[0] = 0;
    b.ai[0] = 2; // very aggressive
    c.template_form = 0x5001, c.template_flags = OSK_TPL_STATS, c.ai[0] = 0;
    static std::vector<u8> t = oskr_table<OskRecNpc>(OSK_FOURCC('N', 'P', 'C', '_'), {{0x5000, a}, {0x5001, b}, {0x5002, c}});
    const void *old = e.qs->t.npc;
    e.qs->t.npc = t.data();
    CHECK(osk_q_npc_part_form(e.qs, 0x5000, OSK_TPL_AI_DATA) == 0x5001);
    CHECK(osk_q_npc_part_form(e.qs, 0x5000, OSK_TPL_STATS) == 0x5000);
    CHECK(osk_q_npc_part_form(e.qs, 0x5000, OSK_TPL_SCRIPT) == 0x5000);
    CHECK(osk_q_npc_part_form(e.qs, 0x5002, OSK_TPL_STATS) == 0x5001);
    RefState *r1 = osk_q_ref(e.qs, 0xF00001, 1), *r2 = osk_q_ref(e.qs, 0xF00002, 1);
    CHECK(r1 && r2);
    if (r1 && r2) {
        r1->flags |= RS_DYNAMIC, r1->base = 0x5000;
        r2->flags |= RS_DYNAMIC, r2->base = 0x5002;
        CHECK(osk_q_av_get(e.qs, 0xF00001, OSK_AV_AGGRESSION) == 2.f);
        CHECK(osk_quest_actor_hostile(e.qs, 0xF00001));
        CHECK(!osk_quest_actor_hostile(e.qs, 0xF00002)); // stats template only: its own aggression 0
        osk_quest_actor_combat_state(e.qs, 0xF00002, OSK_PLAYER_REF, 1); // in combat with the player: hostile
        CHECK(osk_quest_actor_hostile(e.qs, 0xF00002));
        osk_quest_actor_combat_state(e.qs, 0xF00002, 0, 0);
    }
    e.qs->t.npc = old;
}
// issue #22: who attacks the player when the record only names a levelled list ("LvlBanditMissile" -> LCharBanditMissile): the
// record's own AI data and factions are the editor's filler (Unaggressive, no faction), and the game ignored the player
// wherever most bandits, soldiers, Falmer or Forsworn stood.
static u32 base22(void *, u32 ref) { return ref == 0xF10002 ? 0x5100 : ref == 0xF10003 ? 0x5102 : 0; }
static u32 traits22(void *, u32 ref) { return ref == 0xF10002 ? 0x5110 : 0; }
static void test_levelled_hostility(Env &e) {
    OskRecNpc lvl{}, partly{}, near_by{}, nested{}, bandit{}, deer{}, horker{}, worker{};
    lvl.template_form = 0x51F0, lvl.template_flags = 0xFFF;                                       // everything from the list
    partly = lvl, partly.template_flags = 0xFFF & ~OSK_TPL_AI_DATA;                               // "...Aggro1024": its own AI data
    partly.ai[0] = 1, partly.ai[1] = 4, partly.ai[6] = 1, partly.aggro_radius = 600;
    nested.template_form = 0x51F1, nested.template_flags = 0xFFF;                                 // a list of a list
    near_by = partly, near_by.ai[0] = 0, near_by.ai[1] = 2;                                       // Unaggressive, Average: "LvlForswornMissileAggro1024"
    bandit.ai[0] = 2, bandit.ai[1] = 4;
    deer.ai[6] = 1, deer.aggro_radius = 1500;                                                                             // Cowardly: flees
    horker.ai[0] = 1, horker.ai[1] = 2, horker.ai[6] = 1;                                         // no radius in the record
    worker.ai[0] = 1, worker.ai[1] = 4;                                                           // Aggressive, no enemy: a guard
    static std::vector<u8> t = oskr_table<OskRecNpc>(OSK_FOURCC('N', 'P', 'C', '_'), {{0x5100, lvl}, {0x5101, partly}, {0x5102, nested},
        {0x5103, near_by}, {0x5110, bandit}, {0x5111, deer}, {0x5112, horker}, {0x5113, worker}});
    // LVLN: two lists, entries {level, form, count}
    static std::vector<u8> l = oskr_table<OskRecLvl>(OSK_FOURCC('L', 'V', 'L', 'N'), {{0x51F0, OskRecLvl{}}, {0x51F1, OskRecLvl{}}});
    const u32 ent[] = {1, 0x5110, 1, 25, 0x5110, 1, 1, 0x51F0, 1};
    OskRecTableHeader *h = (OskRecTableHeader *)l.data();
    const u32 lo = h->lists_offset;
    l.resize(lo + sizeof ent);
    h = (OskRecTableHeader *)l.data();
    std::memcpy(l.data() + lo, ent, sizeof ent);
    h->lists_count = 9;
    OskRecLvl *lr = (OskRecLvl *)(l.data() + h->rows_offset);
    lr[0].entries.first = 0, lr[0].entries.count = 2, lr[1].entries.first = 2, lr[1].entries.count = 1;
    const void *old = e.qs->t.npc, *oldl = e.qs->t.lvln;
    e.qs->t.npc = t.data();
    e.qs->t.lvln = nullptr;
    const u32 ref = 0xF10001, placed = 0xF10002, deep = 0xF10003; // ref: known to the quest tables; the others are not
    if (RefState *r = osk_q_ref(e.qs, ref, 1)) r->flags |= RS_DYNAMIC, r->base = 0x5100;
    CHECK(!osk_quest_actor_hostile_as(e.qs, ref, 0x5100)); // nobody can say: the filler
    OskQuestWorldFns wf = {};
    wf.actor_traits_npc = traits22;
    wf.actor_base = base22;
    osk_quest_sys_set_world_fns(e.qs, &wf);
    // what the game picked has it: given (as), or by its looks
    CHECK(osk_quest_actor_hostile_as(e.qs, ref, 0x5110) == 1);
    CHECK(osk_quest_actor_hostile_as(e.qs, placed, 0x5100) == 1); // the app names the placed record itself: the issue
    CHECK(osk_quest_actor_hostile(e.qs, placed) == 1);
    CHECK(osk_q_av_get(e.qs, placed, OSK_AV_AGGRESSION) == 2.f);
    CHECK(osk_quest_actor_hostile(e.qs, deep) == 0);
    // nothing picked: an entry of the list, through nested lists
    e.qs->t.lvln = l.data();
    CHECK(osk_quest_actor_hostile_as(e.qs, ref, 0x5100) == 1);
    CHECK(osk_quest_actor_hostile(e.qs, deep) == 1);
    // (what the fight loop asks, all in one: the same as each by itself)
    auto range = [&](u32 who, u32 npc, f32 sight) {
        OskRecAggro r{}, one{};
        f32 shy = -1.f;
        const f32 all = osk_quest_actor_aggro(e.qs, who, npc, sight, &r, &shy), by = osk_quest_actor_aggro_range(e.qs, who, npc, sight);
        if (!osk_quest_actor_rings(e.qs, who, npc, &one)) one = OskRecAggro{};
        CHECK(all == by && shy == osk_quest_actor_shies(e.qs, who, npc) && !memcmp(&r, &one, sizeof r));
        return by;
    };
    auto shies = [&](u32 who, u32 npc) { range(who, npc, 1024.f); return osk_quest_actor_shies(e.qs, who, npc); };
    CHECK(range(placed, 0x5100, 1024.f) == 1024.f); // on sight
    // aggro radius: whoever comes near, at any aggression, unless Cowardly
    auto as = [&](u32 base) { if (RefState *r = osk_q_ref(e.qs, ref, 1)) r->base = base; };
    as(0x5101);
    CHECK(osk_quest_actor_hostile_as(e.qs, ref, 0x5101) == 1);
    CHECK(range(ref, 0x5101, 1024.f) == 600.f);
    CHECK(range(ref, 0x5101, 300.f) == 300.f);
    { // the three rings, by the record the AI data comes from; without the table the one radius
        OskRecAggro r{};
        CHECK(osk_quest_actor_rings(e.qs, ref, 0x5101, &r) && r.warn == 0 && r.warn_attack == 600 && r.attack == 600);
        std::vector<u8> ag = oskr_table<OskRecAggro>(OSK_FOURCC('A', 'G', 'R', 'O'), {{0x5101, OskRecAggro{2048, 600, 300, 0}}});
        e.qs->t.agro = ag.data();
        CHECK(osk_quest_actor_rings(e.qs, ref, 0x5101, &r) && r.warn == 2048 && r.warn_attack == 600 && r.attack == 300);
        CHECK(range(ref, 0x5101, 9000.f) == 2048.f);
        CHECK(!osk_quest_actor_rings(e.qs, placed, 0x5100, &r)); // on sight
        e.qs->t.agro = nullptr;
    }
    as(0x5103);
    CHECK(osk_quest_actor_hostile_as(e.qs, ref, 0x5103) == 1);
    as(0x5112);
    CHECK(range(ref, 0x5112, 1024.f) == 1024.f); // older paks: no radius
    as(0x5111);
    CHECK(osk_quest_actor_hostile_as(e.qs, ref, 0x5111) == 0);
    CHECK(shies(ref, 0x5111) == 1500.f); // a deer: runs from who comes near
    as(0x5101);
    CHECK(shies(ref, 0x5101) == 0.f); // (this one attacks)
    as(0x5113);
    CHECK(shies(ref, 0x5113) == 0.f);
    CHECK(osk_quest_actor_hostile_as(e.qs, ref, 0x5113) == 0 && range(ref, 0x5113, 1024.f) == 0.f);
    { // a script gives a deer courage and takes it (WIThief, DA02, the spriggans' animals); its record says nothing then
        const u32 deer = 0xF0007A;
        if (RefState *r = osk_q_ref(e.qs, deer, 1)) r->flags |= RS_DYNAMIC, r->base = 0x5111;
        CHECK(osk_quest_confidence(e.qs, deer, 0x5111) < 2);
        osk_quest_actor_value_set(e.qs, deer, "Confidence", OSK_QAV_SET, 3.f);
        CHECK(osk_quest_confidence(e.qs, deer, 0x5111) == 3 && shies(deer, 0x5111) == 0.f);
        osk_quest_actor_value_set(e.qs, deer, "Confidence", OSK_QAV_SET, 0.f);
        CHECK(osk_quest_confidence(e.qs, deer, 0x5111) == 0 && shies(deer, 0x5111) == 1500.f);
    }
    // a script set it on the player: from as far as it sees
    as(0x5101);
    osk_quest_actor_combat_state(e.qs, ref, OSK_PLAYER_REF, 1);
    CHECK(osk_quest_actor_aggro_range(e.qs, ref, 0x5101, 1024.f) == 1024.f);
    osk_quest_actor_combat_state(e.qs, ref, 0, 0);
    // a fight that ended by itself (its foe died, it lost the player) leaves it as it was; one a script stopped does not
    CHECK(!osk_quest_combat_stopped(e.qs, ref));
    osk_quest_actor_combat_state(e.qs, ref, 0xF00077, 1); // against somebody else
    CHECK(!osk_quest_combat_stopped(e.qs, ref));
    osk_quest_actor_combat_state(e.qs, ref, 0, 0);
    CHECK(!osk_quest_combat_stopped(e.qs, ref));
    osk_quest_actor_combat_state(e.qs, ref, OSK_PLAYER_REF, 1);
    osk_q_stop_combat_alarm(e.qs, ref);
    CHECK(osk_quest_combat_stopped(e.qs, ref));
    osk_quest_actor_combat_state(e.qs, ref, OSK_PLAYER_REF, 1); // until it is attacked again
    CHECK(!osk_quest_combat_stopped(e.qs, ref));
    osk_quest_actor_combat_state(e.qs, ref, 0, 0);
    // StartCombat again and again adds enemies (CWFinale sets Rikke on the player, Ulfric and Galmar): she took only the last
    as(0x5111);
    CHECK(osk_quest_actor_hostile_as(e.qs, ref, 0x5111) == 0);
    osk_quest_start_combat(e.qs, ref, OSK_PLAYER_REF);
    osk_quest_start_combat(e.qs, ref, 0xF00077);
    osk_quest_start_combat(e.qs, ref, 0xF00078);
    CHECK(osk_quest_combat_target(e.qs, ref) == 0xF00078);
    CHECK(osk_quest_actor_hostile_as(e.qs, ref, 0x5111) == 1);
    CHECK(osk_quest_actors_hostile(e.qs, 0xF00077, 0, ref, 0x5111) == 1); // ... and those it is set on turn on it, by themselves too
    CHECK(osk_quest_actors_hostile(e.qs, 0xF00079, 0, ref, 0x5111) == 0);
    osk_quest_actor_combat_state(e.qs, ref, 0, 0); // the one it fights is down: the others are still its enemies
    CHECK(osk_quest_actor_hostile_as(e.qs, ref, 0x5111) == 1);
    osk_quest_actor_combat_state(e.qs, ref, OSK_PLAYER_REF, 1);
    osk_quest_actor_combat_state(e.qs, ref, 0, 0); // it has lost the player
    CHECK(osk_quest_actor_hostile_as(e.qs, ref, 0x5111) == 0);
    osk_quest_start_combat(e.qs, ref, OSK_PLAYER_REF);
    osk_quest_start_combat(e.qs, ref, 0xF00077);
    osk_quest_stop_combat(e.qs, ref); // StopCombat: out of all of it
    CHECK(osk_quest_combat_stopped(e.qs, ref) && osk_quest_actor_hostile_as(e.qs, ref, 0x5111) == 0);
    osk_quest_set_actor_state(e.qs, ref, OSK_QAS_FIGHT_STOPPED, 0);
    osk_quest_sys_set_world_fns(e.qs, nullptr);
    e.qs->t.npc = old, e.qs->t.lvln = oldl;
}
// Issue #262. SetPlayerEnemy is over after a day, and for guards it counts only with somebody to be attacked on sight; which
// fights a script began; and what a save of 1.4 kept for good is let go by whoever keeps the law.
static void test_player_enemy(Env &e) {
    constexpr u32 LAW = 0x267EA, man = 0xF20001, guard = 0xF20002, sent = 0xF20003, wild = 0xF20004;
    OskRecNpc n{}, w{};
    n.ai[0] = 1, n.ai[1] = 3, n.crime_faction = LAW;
    w.ai[0] = 1, w.ai[1] = 3;
    static std::vector<u8> t = oskr_table<OskRecNpc>(OSK_FOURCC('N', 'P', 'C', '_'), {{0x5120, n}, {0x5121, w}});
    const void *old = e.qs->t.npc;
    e.qs->t.npc = t.data();
    for (u32 r : {man, guard, sent, wild})
        if (RefState *s = osk_q_ref(e.qs, r, 1)) s->flags |= RS_DYNAMIC, s->base = r == wild ? 0x5121 : 0x5120;
    *osk_q_kv(e.qs, KV_FACTION, guard, osk_rec_dobj(OSK_DOBJ_GUARD_FACTION), 1) = 1000u;
    CHECK(osk_quest_is_guard(e.qs, guard) && !osk_quest_is_guard(e.qs, man));
    const auto hates = [&](u32 r) { return osk_quest_actor_hostile_by_nature(e.qs, r, 0); };
    const f32 day = e.qs->game_days;
    CHECK(!hates(man) && !hates(guard));
    osk_q_player_enemy(e.qs, LAW, 1);
    CHECK(hates(man) && !hates(guard));
    osk_quest_set_actor_state(e.qs, OSK_PLAYER_REF, OSK_QAS_ATTACK_ON_SIGHT, 1); // a vampire who shows it
    CHECK(hates(man) && hates(guard));
    e.qs->game_days = day + 3.;
    CHECK(hates(man) && hates(guard)); // as long as they do
    osk_quest_set_actor_state(e.qs, OSK_PLAYER_REF, OSK_QAS_ATTACK_ON_SIGHT, 0); // cured
    CHECK(!hates(man) && !hates(guard));
    e.qs->game_days = day;
    CHECK(hates(man) && !hates(guard));
    osk_q_player_enemy(e.qs, LAW, 0);
    CHECK(!hates(man));

    osk_quest_actor_combat_state(e.qs, man, OSK_PLAYER_REF, 1);
    osk_quest_actor_combat_state(e.qs, guard, OSK_PLAYER_REF, 1);
    osk_quest_start_combat(e.qs, sent, OSK_PLAYER_REF);
    osk_quest_actor_combat_state(e.qs, wild, OSK_PLAYER_REF, 1);
    CHECK(!osk_quest_combat_sent(e.qs, man) && osk_quest_combat_sent(e.qs, sent));
    u32 who[8], k = osk_quest_combat_provoked(e.qs, who, 8);
    CHECK(k == 3 && std::count(who, who + k, sent) == 0);
    osk_quest_actor_combat_state(e.qs, sent, 0, 0);
    CHECK(!osk_quest_combat_sent(e.qs, sent));
    osk_quest_start_combat(e.qs, sent, OSK_PLAYER_REF);

    std::vector<u8> buf(1 << 20);
    const u32 size = osk_quest_save(e.qs, buf.data(), (u32)buf.size());
    CHECK(size && osk_quest_load(e.qs, buf.data(), size) == OSK_OK);
    CHECK(osk_quest_combat_target(e.qs, guard) == OSK_PLAYER_REF && osk_quest_combat_sent(e.qs, sent) && !osk_quest_combat_sent(e.qs, wild)); // this version's: as it was
    // the same from 1.4: it does not say who was sent, and SetPlayerEnemy was a reaction for good
    osk_q_kv_remove(e.qs, KV_COMBAT, sent, OSK_Q_FIGHT_SENT);
    const u32 had = osk_quest_save(e.qs, buf.data(), (u32)buf.size()), tag4 = OSK_FOURCC('F', 'G', 'T', 'S'), one = 1;
    bool found = false;
    for (u32 i = 0; i + 12 <= had && !found; i++)
        if (!std::memcmp(&buf[i], &tag4, 4)) std::memcpy(&buf[i + 8], &one, 4), found = true;
    CHECK(found && osk_quest_load(e.qs, buf.data(), had) == OSK_OK);
    CHECK(!osk_quest_combat_target(e.qs, guard) && !osk_quest_combat_target(e.qs, man));
    CHECK(osk_quest_combat_sent(e.qs, wild)); // nobody's law: a script may have sent them
    for (u32 r : {man, guard, sent, wild}) osk_quest_actor_combat_state(e.qs, r, 0, 0);
    e.qs->t.npc = old;
}
// What somebody has at the player's level: the entry of its levelled list, by its encounter zone and level modifier, and the
// health that record has (numbers of Skyrim.esm: a level 1 bandit 35, a giant 591).
static s32 g_player_level;
static void test_levels(Env &e) {
    OskRecRace man{}, bear{};
    man.skeleton_key[0] = 1, man.start_health = 50.f, man.start_magicka = 50.f, man.start_stamina = 50.f;
    man.skill_boosts[0] = OSK_AV_FIRST_SKILL, man.skill_boosts[1] = 10;
    bear.skeleton_key[0] = 2, bear.start_health = 200.f;
    OskRecClas cl{};
    cl.health_weight = 2, cl.stamina_weight = 1, cl.skill_weights[0] = 3, cl.skill_weights[1] = 1;
    auto npc = [](s16 level, s16 offset, u32 flags, u32 race) {
        OskRecNpc n{};
        n.level = level, n.health_offset = offset, n.acbs_flags = flags, n.race = race, n.klass = 0x5301, n.health = 999;
        n.skill_values[0] = 33;
        return n;
    };
    OskRecNpc filler = npc(1, 0, 0x10, 0x5201);
    filler.template_form = 0x51F0, filler.template_flags = 0xFFF;
    static std::vector<u8> t = oskr_table<OskRecNpc>(OSK_FOURCC('N', 'P', 'C', '_'), {{0x5100, filler}, {0x5111, npc(1, -15, 0x10, 0x5201)},
        {0x5112, npc(5, 0, 0x10, 0x5201)}, {0x5113, npc(14, 100, 0x10, 0x5201)}, {0x5114, npc(16, 0, 0x10, 0x5202)},
        {0x5115, npc(32, 541, 0, 0x5201)}, {0x5116, npc(1000, 0, 0x90, 0x5201)}});
    static std::vector<u8> r = oskr_table<OskRecRace>(OSK_FOURCC('R', 'A', 'C', 'E'), {{0x5201, man}, {0x5202, bear}});
    static std::vector<u8> c = oskr_table<OskRecClas>(OSK_FOURCC('C', 'L', 'A', 'S'), {{0x5301, cl}});
    static std::vector<u8> l = oskr_table<OskRecLvl>(OSK_FOURCC('L', 'V', 'L', 'N'), {{0x51F0, OskRecLvl{}}});
    const u32 ent[] = {1, 0x5111, 1, 5, 0x5112, 1, 14, 0x5113, 1, 14, 0x5114, 1};
    const u32 lo = ((OskRecTableHeader *)l.data())->lists_offset;
    l.resize(lo + sizeof ent);
    std::memcpy(l.data() + lo, ent, sizeof ent);
    OskRecTableHeader *h = (OskRecTableHeader *)l.data();
    h->lists_count = 12;
    ((OskRecLvl *)(l.data() + h->rows_offset))->entries.count = 4;
    static const OskRecActorLevel zone = {0x5401, 3, 8, 20, 0}, easy = {0, 1, 0, 0, 0}; // hard, levels 8 to 20; easy
    static std::vector<u8> z = oskr_table<OskRecActorLevel>(OSK_FOURCC('A', 'L', 'V', 'L'), {{0xF20002, easy}, {0xF20003, zone}, {0xF20004, zone}});
    OskQuestSys *qs = e.qs;
    const OskQuestTables old = qs->t;
    const OskQuestAvFns avf = qs->avf;
    const double day = qs->game_days;
    qs->t.npc = t.data(), qs->t.race = r.data(), qs->t.clas = c.data(), qs->t.lvln = l.data(), qs->t.alvl = z.data();
    qs->avf = OskQuestAvFns{};
    qs->avf.level = [](void *, u32 a) -> s32 { return a == OSK_PLAYER_REF ? g_player_level : -1; };
    auto at = [&](u32 ref, u32 npc, s32 level) {
        OskQuestActorStats st{};
        g_player_level = level;
        CHECK(osk_quest_actor_stats(qs, ref, npc, &st) == 1);
        return st;
    };
    const u32 plain = 0xF20001, weak = 0xF20002, zoned = 0xF20003, beside = 0xF20004;
    CHECK(at(plain, 0x5100, 1).npc == 0x5111 && at(plain, 0x5100, 1).health == 35.f);
    CHECK(at(plain, 0x5100, 4).npc == 0x5111 && at(plain, 0x5100, 5).npc == 0x5112);
    CHECK(at(plain, 0x5100, 5).health == 50.f + 4 * 5 + 27); // the level, and the class's share of 40 in whole points (the odd one to its heaviest)
    CHECK(at(plain, 0x5100, 5).magicka == 50.f && at(plain, 0x5100, 5).stamina == 50.f + 13);
    CHECK(at(plain, 0x5100, 5).level == 5 && at(plain, 0x5100, 5).skill[0] == 33);
    for (u32 k = 0; k < 16; k++) CHECK(at(0xF20010 + k, 0x5100, 40).npc >= 0x5113); // either of the two at 14...
    CHECK(at(weak, 0x5100, 14).npc == 0x5111 && at(weak, 0x5100, 16).npc == 0x5112); // a third of the player's level
    // ... but a man does not turn out to have a bear's
    OskQuestWorldFns wf = {};
    wf.actor_traits_npc = [](void *, u32) -> u32 { return 0x5111; };
    osk_quest_sys_set_world_fns(qs, &wf);
    for (u32 k = 0; k < 16; k++) CHECK(at(0xF20010 + k, 0x5100, 40).npc == 0x5113);
    CHECK(at(plain, 0x5100, 40).health == 50.f + 100.f + 13 * 5 + 87); // its offset once
    osk_quest_sys_set_world_fns(qs, nullptr);
    // a zone keeps the level it was first seen at, for everybody in it, until it resets
    CHECK(at(zoned, 0x5100, 1).npc == 0x5112);
    CHECK(at(beside, 0x5100, 30).npc == 0x5112);
    qs->game_days += 11.;
    CHECK(osk_q_encounter_level(qs, beside, 0) == 20);
    qs->game_days = day;
    // nobody's level but its own, and one that goes with the player's
    CHECK(at(0xF20030, 0x5115, 1).health == 591.f && at(0xF20030, 0x5115, 60).health == 591.f && at(0xF20030, 0x5115, 60).level == 32);
    const OskQuestActorStats ten = at(0xF20031, 0x5116, 10);
    CHECK(ten.level == 10 && ten.health == 50.f + 9 * 5 + 60);
    CHECK(ten.skill[0] == 15 + 10 + 9 * 8 * 3 / 4 && ten.skill[1] == 15 + 9 * 8 / 4 && ten.skill[2] == 15);
    // and scripts and conditions see the same
    f32 hp = 0.f;
    wf.actor_base = [](void *, u32) -> u32 { return 0x5100; };
    osk_quest_sys_set_world_fns(qs, &wf);
    g_player_level = 5;
    CHECK(osk_quest_actor_value(qs, 0xF20040, OSK_AV_IDX_HEALTH, 1, &hp) && hp == 97.f);
    CHECK(osk_q_actor_level(qs, 0xF20040) == 5);
    osk_quest_sys_set_world_fns(qs, nullptr);
    // the game shows the list's own entry: every part is that one's, and it stays the one that was met
    osk_quest_people_follow(qs, 1);
    auto who = [&](u32 ref, u32 npc, s32 level, int met) {
        OskQuestPerson p{};
        g_player_level = level;
        CHECK(osk_quest_person(qs, ref, npc, met, &p) == 1);
        return p;
    };
    const u32 one = 0xF20050, two = 0xF20051;
    OskQuestPerson p = who(one, 0x5100, 1, 0);
    CHECK(p.base == 0x5100 && p.entry == 0x5111 && p.level == 1);
    CHECK(p.traits == 0x5111 && p.stats == 0x5111 && p.ai == 0x5111 && p.inventory == 0x5111 && p.named == 0x5111 && p.spells == 0x5111);
    CHECK(who(one, 0x5100, 5, 0).entry == 0x5112); // only looked at
    CHECK(who(one, 0x5100, 5, 1).entry == 0x5112 && who(one, 0x5100, 40, 0).entry == 0x5112 && who(one, 0x5100, 40, 1).level == 5);
    CHECK(at(one, 0x5100, 40).npc == 0x5112); // its health too
    p = who(0xF20060, 0x5100, 40, 1);
    CHECK((p.entry == 0x5113 || p.entry == 0x5114) && p.traits == p.entry && at(0xF20060, 0x5100, 40).npc == p.entry);
    CHECK(who(zoned, 0x5100, 40, 0).level == 8); // the zone still has it
    p = who(0xF20061, 0x5115, 40, 1);            // nobody chose: itself
    CHECK(!p.entry && p.traits == 0x5115 && p.inventory == 0x5115);
    who(two, 0x5100, 5, 1);
    osk_quest_actor_killed(qs, two, OSK_PLAYER_REF);
    std::vector<u8> sv(1 << 20);
    const OskQuestTables mine = qs->t;
    qs->t = old; // (the fixture's scripts are in its own)
    const u32 sn = osk_quest_save(qs, sv.data(), (u32)sv.size());
    qs->t = mine;
    qs->game_days += 11.; // its cell reset; the dead lie there as they were
    CHECK(who(one, 0x5100, 40, 0).entry >= 0x5113 && who(two, 0x5100, 40, 0).entry == 0x5112);
    for (u32 k = 0; k < 3000; k++) who(0xF30000 + k, 0x5100, 40, 1); // a long walk: the first ones are forgotten, the dead not
    u32 met = 0;
    for (u32 i = 0; i < qs->kv_cap; i++) met += qs->kv[i].kind == KV_XSTATE && qs->kv[i].b == OSK_QX_MET;
    CHECK(met && met <= qs->kv_cap / 4 && who(two, 0x5100, 40, 0).entry == 0x5112 && who(0xF30000 + 2999, 0x5100, 5, 0).level == 40);
    qs->t = old;
    CHECK(sn && osk_quest_load(qs, sv.data(), sn) == OSK_OK);
    qs->t = mine;
    qs->game_days = day;
    CHECK(who(one, 0x5100, 40, 0).entry == 0x5112 && who(two, 0x5100, 40, 0).entry == 0x5112); // and after loading
    osk_quest_people_follow(qs, 0);
    qs->t = old, qs->avf = avf;
    std::memset(qs->stats_memo, 0, sizeof qs->stats_memo);
}
// Words of power, spells / shouts and the voice slot: kept in the value store and saved with the quest state;
// equipping the same shout again sends no second OnObjectEquipped.
static void test_q5_words(Env &e) {
    OskQuestSys *qs = e.qs;
    CHECK(osk_quest_word_state(qs, 0x6001) == 0);
    osk_quest_set_word_state(qs, 0x6001, OSK_QWORD_LEARNED);
    CHECK(osk_quest_word_state(qs, 0x6001) == OSK_QWORD_LEARNED);
    osk_quest_set_word_state(qs, 0x6001, OSK_QWORD_UNLOCKED);
    CHECK(osk_quest_word_state(qs, 0x6001) == (OSK_QWORD_LEARNED | OSK_QWORD_UNLOCKED));
    CHECK(!osk_quest_has_spell(qs, OSK_PLAYER_REF, 0x6100));
    osk_quest_add_spell(qs, OSK_PLAYER_REF, 0x6100, 1);
    CHECK(osk_quest_has_spell(qs, OSK_PLAYER_REF, 0x6100));
    OskQuestAiStats s0, s1;
    osk_quest_ai_stats(qs, &s0);
    osk_quest_object_equipped(qs, OSK_PLAYER_REF, 0x6100, 0, 1);
    osk_quest_object_equipped(qs, OSK_PLAYER_REF, 0x6100, 0, 1);
    osk_quest_spell_cast(qs, OSK_PLAYER_REF, 0x6200);
    osk_quest_magic_effect_applied(qs, ACHR_BOSS, OSK_PLAYER_REF, 0x6300);
    osk_quest_ai_stats(qs, &s1);
    CHECK(s1.magic_events - s0.magic_events == 3);
    CHECK(osk_quest_equipped_shout(qs, OSK_PLAYER_REF) == 0x6100);
    std::vector<u8> buf(1 << 20);
    u32 n = osk_quest_save(qs, buf.data(), (u32)buf.size());
    osk_quest_add_spell(qs, OSK_PLAYER_REF, 0x6100, 0);
    CHECK(!osk_quest_has_spell(qs, OSK_PLAYER_REF, 0x6100));
    CHECK(n > 0 && osk_quest_load(qs, buf.data(), n) == OSK_OK);
    CHECK(osk_quest_word_state(qs, 0x6001) == (OSK_QWORD_LEARNED | OSK_QWORD_UNLOCKED));
    CHECK(osk_quest_has_spell(qs, OSK_PLAYER_REF, 0x6100) && osk_quest_equipped_shout(qs, OSK_PLAYER_REF) == 0x6100);
}

// ---------------------------------------------------------------- T-QUEST6
// Magic effects on actors (HasMagicEffect / HasMagicEffectWithKeyword over the MGEF keyword index), conjured actors
// (Shout / UseMagic packages: MQ105's phantoms), the shouts reaching them, and script lock state (lockpicking).
static void test_q6(Env &e) {
    OskQuestSys *qs = e.qs;
    static const u32 fkw[2 + 6 + 3] = {2, 3, 0x7001, 0, 2, 0x7002, 2, 1, 0xA1, 0xA2, 0xA3};
    static const u32 summ[1 + 2] = {1, 0x7100, NPC_WOLF};
    const void *ok = qs->t.fkw, *os = qs->t.summ;
    qs->t.fkw = fkw;
    qs->t.summ = summ;
    const u32 *k = nullptr;
    u32 n = 0;
    CHECK(osk_q_form_keywords_magic(qs, 0x7002, &k, &n) && n == 1 && k[0] == 0xA3);
    CHECK(!osk_q_form_keywords_magic(qs, 0x7003, &k, &n));
    CHECK(!osk_quest_has_magic_effect(qs, ACHR_BOSS, 0x7001, 0));
    osk_quest_magic_effect_applied(qs, ACHR_BOSS, OSK_PLAYER_REF, 0x7001);
    CHECK(osk_quest_has_magic_effect(qs, ACHR_BOSS, 0x7001, 0));
    CHECK(osk_quest_has_magic_effect(qs, ACHR_BOSS, 0, 0xA2));
    CHECK(!osk_quest_has_magic_effect(qs, ACHR_BOSS, 0, 0xA3));
    CHECK(!osk_quest_has_magic_effect(qs, OSK_PLAYER_REF, 0x7001, 0));
    qs->fx_clock += OSK_Q_FX_SECONDS + 1.f; // the effect ran out
    CHECK(!osk_quest_has_magic_effect(qs, ACHR_BOSS, 0x7001, 0));
    // a Summon Creature spell conjures its NPC_ at the caster, one living summon per caster
    CHECK(osk_q_summon_npc(qs, 0x7100) == NPC_WOLF && osk_q_summon_npc(qs, 0x7101) == 0);
    CHECK(osk_quest_actor_cast(qs, ACHR_BOSS, 0x7101, 0) == 0); // no summon effect
    u32 s1 = osk_quest_actor_cast(qs, ACHR_BOSS, 0x7100, 0);
    CHECK(s1 != 0);
    CHECK(osk_quest_actor_cast(qs, ACHR_BOSS, 0x7100, 0) == 0); // the first one still stands
    f32 p[3] = {0, 0, 0};
    u32 w = 0, c = 0, near[8];
    CHECK(osk_quest_ref_position(qs, s1, p, &w, &c));
    u32 nn = osk_quest_dynamic_actors_near(qs, p, w, c, 500.f, near, 8);
    int found = 0;
    for (u32 i = 0; i < nn; i++) found |= near[i] == s1;
    CHECK(found);
    osk_quest_actor_killed(qs, s1, OSK_PLAYER_REF); // the player shouted it down: the caster may conjure the next
    nn = osk_quest_dynamic_actors_near(qs, p, w, c, 500.f, near, 8);
    found = 0;
    for (u32 i = 0; i < nn; i++) found |= near[i] == s1;
    CHECK(!found);
    u32 s2 = osk_quest_actor_cast(qs, ACHR_BOSS, 0x7100, 0);
    CHECK(s2 != 0 && s2 != s1);
    // lock state: never set by a script (-1), then locked / picked
    s32 lv = -1;
    CHECK(osk_quest_ref_lock(qs, REF_CHEST, &lv) == -1 && lv == 0);
    osk_quest_ref_set_locked(qs, REF_CHEST, 1);
    CHECK(osk_quest_ref_lock(qs, REF_CHEST, &lv) == 1);
    osk_quest_ref_set_locked(qs, REF_CHEST, 0);
    CHECK(osk_quest_ref_lock(qs, REF_CHEST, &lv) == 0);
    // an item the player carries is used from the inventory (OnEquipped / OnRead on its reference): found by base
    u32 base = osk_q_ref_base(qs, REF_CHEST);
    CHECK(base != 0);
    CHECK(osk_quest_item_equipped(qs, OSK_PLAYER_REF, base, 0) == 0); // not carried
    osk_q_ref_set_container(qs, REF_CHEST, OSK_PLAYER_REF);
    CHECK(osk_quest_item_equipped(qs, OSK_PLAYER_REF, base, 0) == REF_CHEST);
    osk_q_ref_set_container(qs, REF_CHEST, 0);
    qs->t.fkw = ok;
    qs->t.summ = os;
}

// ---------------------------------------------------------------- T-QUEST7
static int t7n(Env &e, u32 form, u16 n, const char *var) {
    OskScriptValue v{};
    u32 id = osk_script_name(e.vm, var);
    return osk_script_form_get_var(e.vm, form, n, id, &v) == OSK_OK && v.v.i != 0;
}
static int t7(Env &e, u32 form, const char *var) { return t7n(e, form, 0, var); }
static void test_q7(Env &e) {
    OskQuestSys *qs = e.qs;
    // exterior locations: the cell's own, else the world's
    CHECK(osk_quest_exterior_location(qs, 0x3C, 1, 2) == LOC);
    CHECK(osk_quest_exterior_location(qs, 0x3C, 9, -9) == LOC2);
    CHECK(osk_quest_exterior_location(qs, 0x3D, 1, 2) == 0);
    const u32 w0 = qs->player_world, c0 = qs->player_cell;
    f32 p0[3];
    std::memcpy(p0, qs->player_pos, 12);
    qs->player_world = 0x3C, qs->player_cell = 0;
    qs->player_pos[0] = 450.f, qs->player_pos[1] = 200.f, qs->player_pos[2] = 0.f;
    // activate parents: the lever works T7B after its delay
    CHECK(qs->t.xapr != nullptr);
    osk_quest_activate(qs, T7LEVER, OSK_PLAYER_REF);
    run(e, 4);
    CHECK(!t7(e, T7B, "t7act"));
    run(e, 20);
    CHECK(t7(e, T7B, "t7act"));
    // OnUpdate: to every script on the ref that registered, T7Upd included
    run(e, 20);
    CHECK(t7(e, T7B, "t7upd"));
    // 100 animation events registered in one go: the table is full; once they were delivered the next one still fits
    OskQuestAiStats s0, s1;
    osk_quest_ai_stats(qs, &s0);
    CHECK(s0.anim_regs >= 96 && s0.anim_evicted == 0);
    run(e, 60 * 8);
    // a shout hits scripted objects within its reach and cone, T7C (disabled) and the far fog not
    const f32 back[3] = {-1.f, 0.f, 0.f}, ahead[3] = {1.f, 0.f, 0.f}, far_pos[3] = {-100.f, 200.f, 0.f};
    CHECK(osk_quest_shout_objects(qs, OSK_PLAYER_REF, 0x6200, far_pos, back, 2048.f) == 0);
    CHECK(osk_quest_shout_objects(qs, OSK_PLAYER_REF, 0x6200, far_pos, ahead, 2048.f) == 1);
    run(e, 4);
    CHECK(t7(e, T7B, "t7hit"));
    osk_quest_ai_stats(qs, &s1);
    CHECK(s1.anim_regs == s0.anim_regs + 1 && s1.anim_evicted == 1);
    // ... its OnHit enabled T7C, loaded and never touched before: attached, OnLoad
    CHECK(!osk_quest_ref_disabled(qs, T7C));
    CHECK(t7(e, T7C, "t7load"));
    // the shout trigger (script on its base, not persistent) is known by position
    const f32 at_fog[3] = {5000.f, 8800.f, 0.f};
    CHECK(osk_quest_shout_objects(qs, OSK_PLAYER_REF, 0x6200, at_fog, nullptr, 600.f) == 1);
    run(e, 2);
    CHECK(t7(e, T7FOG, "t7hit"));
    // magic effect scripts: OnEffectStart on the target, OnEffectFinish when it runs out
    osk_quest_magic_effect_applied(qs, ACHR_BOSS, OSK_PLAYER_REF, T7MGEF);
    run(e, 2);
    // held it goes on; cast again, the one before ends and another begins, but not for what came in the same moment
    osk_quest_magic_effect_applied(qs, ACHR_BOSS, OSK_PLAYER_REF, T7MGEF);
    run(e, 2);
    CHECK(!t7(e, T7MGEF, "t7end"));
    osk_quest_magic_effect_anew(qs, ACHR_BOSS, T7MGEF);
    osk_quest_magic_effect_applied(qs, ACHR_BOSS, OSK_PLAYER_REF, T7MGEF);
    osk_quest_magic_effect_anew(qs, ACHR_BOSS, T7MGEF);
    osk_quest_magic_effect_applied(qs, ACHR_BOSS, OSK_PLAYER_REF, T7MGEF);
    run(e, 2);
    CHECK(t7n(e, T7MGEF, 0, "t7end") && t7n(e, T7MGEF, 1, "t7fx") && !t7n(e, T7MGEF, 1, "t7end"));
    CHECK(!t7n(e, T7MGEF, 2, "t7fx"));
    run(e, 60 * 11);
    CHECK(t7n(e, T7MGEF, 1, "t7end"));
    // essential by script (ActorBase.SetEssential): goes down, gets up again
    CHECK(!(osk_quest_actor_protection(qs, ACHR_BOSS) & OSK_QACT_ESSENTIAL));
    u32 *k = osk_q_kv(qs, KV_BASEFLAG, NPC, 0, 1);
    CHECK(k != nullptr);
    if (k) *k = OSK_QACT_ESSENTIAL | OSK_QACT_ESSENTIAL * OSK_Q_BF_SET;
    CHECK(osk_quest_actor_protection(qs, ACHR_BOSS) & OSK_QACT_ESSENTIAL);
    if (RefState *rb = osk_q_ref(qs, ACHR_BOSS, 1)) rb->flags &= ~(u32)RS_DEAD; // an earlier test killed it
    CHECK(!osk_quest_actor_bleeding(qs, ACHR_BOSS));
    osk_quest_actor_bleedout(qs, ACHR_BOSS);
    CHECK(osk_quest_actor_bleeding(qs, ACHR_BOSS));
    run(e, 60 * (OSK_Q_BLEED_SECONDS + 2));
    CHECK(!osk_quest_actor_bleeding(qs, ACHR_BOSS));
    qs->player_world = w0, qs->player_cell = c0;
    std::memcpy(qs->player_pos, p0, 12);
}

// ---------------------------------------------------------------- T-QUEST8
static s32 t8(Env &e, u32 form, u16 alias, const char *var) {
    OskScriptValue v{};
    return osk_script_form_get_var(e.vm, form, alias, osk_script_name(e.vm, var), &v) == OSK_OK ? v.v.i : -1;
}
// earlier tests killed the quest's man and put him away: the quest, which names him, would not start again
static void boss_back(OskQuestSys *qs) {
    if (RefState *r = osk_q_ref(qs, ACHR_BOSS, 1)) r->flags = (r->flags & ~(u32)(RS_DEAD | RS_DISABLED)) | RS_DISABLED_SET;
}
static void test_q8(Env &e) {
    OskQuestSys *qs = e.qs;
    // a quest that runs again starts over: stages, objectives, aliases
    osk_quest_set_stage(qs, QUEST, 20);
    osk_quest_stop(qs, QUEST);
    run(e, 60);
    boss_back(qs);
    CHECK(osk_quest_start(qs, QUEST) && osk_quest_is_running(qs, QUEST));
    CHECK(osk_quest_get_stage(qs, QUEST) == 0 && !osk_quest_stage_done(qs, QUEST, 20) && !osk_quest_is_completed(qs, QUEST));
    run(e, 60);
    CHECK(osk_quest_objective_state(qs, QUEST, 10) == OSK_QOBJ_DISPLAYED);
    CHECK(osk_quest_alias_ref(qs, QUEST, 1) == REF_CHEST);
    // activating a reference reaches the scripts of the aliases it fills
    osk_quest_activate(qs, REF_CHEST, OSK_PLAYER_REF);
    run(e);
    CHECK(t8(e, QUEST, 2, "nOnActivate") == 1);
    // events of a reference (trigger volumes): its aliases' scripts too
    OskScriptValue who = osk_script_obj(OSK_PLAYER_REF, 0);
    osk_q_ref_event(qs, REF_CHEST, osk_script_name(e.vm, "OnTriggerEnter"), &who, 1);
    run(e);
    CHECK(t8(e, QUEST, 2, "nOnTriggerEnter") == 1 && t8(e, QUEST, 2, "nOnTriggerLeave") == 0);
    // an object that activates itself in a state without OnActivate does not hear it when it is back in the first one
    osk_quest_activate(qs, T8BTN, OSK_PLAYER_REF);
    run(e, 30);
    CHECK(t8(e, T8BTN, 0, "pressed") == 1);
    osk_quest_activate(qs, T8BTN, OSK_PLAYER_REF);
    run(e, 30);
    CHECK(t8(e, T8BTN, 0, "pressed") == 2);
    // Location.IsChild: the other location lies inside this one
    osk_quest_vm_attach_on_demand(&e.vmu, e.vm, T8FN, 0);
    OskScriptInst fn = osk_script_instance_find(e.vm, T8FN, 0, osk_script_name(e.vm, "T8Fn"));
    CHECK(fn != 0);
    OskScriptValue a[2] = {osk_script_obj(LOC2, 0), osk_script_obj(LOC3, 0)};
    osk_script_call(e.vm, fn, osk_script_name(e.vm, "Child"), a, 2);
    run(e);
    CHECK(t8(e, T8FN, 0, "child") == 1);
    std::swap(a[0], a[1]);
    osk_script_call(e.vm, fn, osk_script_name(e.vm, "Child"), a, 2);
    run(e);
    CHECK(t8(e, T8FN, 0, "child") == 0);
    // perks by script
    CHECK(!osk_q_has_perk(qs, ACHR_BOSS, T8PERK));
    a[0] = osk_script_obj(ACHR_BOSS, 0), a[1] = osk_script_obj(T8PERK, 0);
    osk_script_call(e.vm, fn, osk_script_name(e.vm, "Perk"), a, 2);
    run(e);
    CHECK(osk_q_has_perk(qs, ACHR_BOSS, T8PERK) && !osk_q_has_perk(qs, OSK_PLAYER_REF, T8PERK));
    // what a thing's script listens for comes when it was told to play, also just before; never by itself (a mill that nobody
    // touched was sabotaged), nor all of it when one thing plays
    {
        const auto say = [&](const char *f, const char *n) {
            OskScriptValue v = osk_script_string(e.vm, n);
            osk_script_call(e.vm, fn, osk_script_name(e.vm, f), &v, 1);
            run(e, 2);
        };
        say("Listen", "Broken");
        run(e, 60 * 8);
        CHECK(t8(e, T8FN, 0, "heard") == 0);
        say("Plays", "Saws");
        run(e, 60 * 8);
        CHECK(t8(e, T8FN, 0, "heard") == 1);
        say("Listen", "Done"); // (it plays already)
        run(e, 60 * 8);
        CHECK(t8(e, T8FN, 0, "heard") == 2);
        say("Plays", "Saws");
        run(e, 60 * 8);
        CHECK(t8(e, T8FN, 0, "heard") == 2);
        run(e, 60 * 40);
        say("Listen", "LoopDone"); // a stand that goes round and round: at the end of each round, however long ago it was set going
        run(e, 60 * 3);
        CHECK(t8(e, T8FN, 0, "heard") == 2);
        run(e, 60 * 2);
        CHECK(t8(e, T8FN, 0, "heard") == 3);
        // who is taken up to the sky (Septimus Signus): only the idle that does it says so, near its end, however long the scene
        // has run and whatever else he plays before
        OskScriptValue two[2] = {osk_script_obj(ACHR_BOSS, 0), osk_script_string(e.vm, "T02Ascend")};
        osk_script_call(e.vm, fn, osk_script_name(e.vm, "ListenTo"), two, 2);
        run(e, 60 * 9);
        CHECK(t8(e, T8FN, 0, "heard") == 3);
        two[1] = osk_script_obj(0xF3A95, 0); // (he draws the blood)
        osk_script_call(e.vm, fn, osk_script_name(e.vm, "Idle"), two, 2);
        run(e, 60 * 9);
        CHECK(t8(e, T8FN, 0, "heard") == 3);
        two[1] = osk_script_obj(0xF3A9A, 0);
        osk_script_call(e.vm, fn, osk_script_name(e.vm, "Idle"), two, 2);
        run(e, 60 * 4);
        CHECK(t8(e, T8FN, 0, "heard") == 3);
        run(e, 60);
        CHECK(t8(e, T8FN, 0, "heard") == 4);
        // Disable with a fade: there, and enabled, for the two seconds that takes, and Disable waits for it (DisableNoWait
        // does not); enabled again meanwhile it stays; a save made meanwhile has it gone
        const u32 fades[2] = {ACHR_BOSS, REF_MARKER};
        const RefState were[2] = {*osk_q_ref(qs, ACHR_BOSS, 1), *osk_q_ref(qs, REF_MARKER, 1)};
        for (const u32 f : fades) osk_quest_ref_set_disabled(qs, f, 0);
        const OskScriptValue gone[2] = {osk_script_obj(ACHR_BOSS, 0), osk_script_obj(REF_MARKER, 0)};
        u32 left[OSK_QUEST_FADING_MAX];
        osk_script_call(e.vm, fn, osk_script_name(e.vm, "Vanish"), gone, 2);
        run(e, 110);
        CHECK(osk_quest_refs_fading(qs, left) == 2);
        for (const u32 f : fades) CHECK(!osk_quest_ref_disabled(qs, f));
        CHECK(t8(e, T8FN, 0, "heard") == 4);
        run(e, 20);
        for (const u32 f : fades) CHECK(osk_quest_ref_disabled(qs, f));
        CHECK(t8(e, T8FN, 0, "heard") == 5 && !osk_quest_refs_fading(qs, left));
        for (const u32 f : fades) osk_quest_ref_set_disabled(qs, f, 0);
        osk_script_call(e.vm, fn, osk_script_name(e.vm, "Vanish"), gone, 2);
        run(e, 30);
        osk_quest_ref_set_disabled(qs, ACHR_BOSS, 0);
        osk_quest_save(qs, nullptr, 0);
        CHECK(!osk_quest_ref_disabled(qs, ACHR_BOSS) && osk_quest_ref_disabled(qs, REF_MARKER));
        run(e, 150);
        CHECK(!osk_quest_ref_disabled(qs, ACHR_BOSS) && t8(e, T8FN, 0, "heard") == 6);
        for (int i = 0; i < 2; i++) *osk_q_ref(qs, fades[i], 1) = were[i];
        osk_q_bump_enable_gen(qs);
    }
    // a race's keywords (RAKW: one race, one keyword)
    OskRecList one{0, 1};
    std::vector<u8> rk = oskr_table<OskRecList>(OSK_FOURCC('R', 'A', 'K', 'W'), {{0x8001, one}});
    const u32 kw = KW;
    std::memcpy(rk.data() + ((const OskRecTableHeader *)rk.data())->lists_offset, &kw, 4);
    qs->t.rakw = rk.data();
    CHECK(osk_q_race_has_keyword(qs, 0x8001, KW) && !osk_q_race_has_keyword(qs, 0x8001, KW + 1) && !osk_q_race_has_keyword(qs, 0x8002, KW));
    qs->t.rakw = nullptr;
}

// ---------------------------------------------------------------- MQ101 intro triggers, Escort, scenes & looping lines
namespace {
struct MqLineEvt { u32 speaker, topic, info; f32 t; };
struct MqLineLog {
    std::vector<MqLineEvt> evts;
    f32 clock = 0.f;
};
f32 mq_scene_line(void *user, u32 speaker, u32 topic, u32 info) {
    auto *lg = (MqLineLog *)user;
    lg->evts.push_back({speaker, topic, info, lg->clock});
    return 1.5f;
}
}  // namespace

static void test_mq101_triggers_and_scenes() {
    enum : u32 {
        Q_DA = 0x1100, NPC_HADVAR = 0x1110, NPC_RALOF = 0x1111, NPC_ALDUIN = 0x1112,
        REF_HADVAR = 0x1120, REF_RALOF = 0x1121, REF_ALDUIN = 0x1122,
        MARK_ESCORT = 0x1130, MARK_HADVAR_F = 0x1131, MARK_RALOF_F = 0x1132, MARK_BAIT = 0x1133,
        TRIG_192 = 0x1140, TRIG_158 = 0x1141, TRIG_ONLOAD = 0x1142, TRIG_KW = 0x1143, TRIG_ALL = 0x1144, KW_ONLY = 0x1158, ACTI_TRIG_KW = 0x1159,
        ACTI_TRIG = 0x1150, ACTI_TRIG_LOAD = 0x1152, STAT_M = 0x1151, WCELL_M = 0x1160,
        PK_ESCORT = 0x1170, PK_HADVAR_F = 0x1171, PK_RALOF_F = 0x1172, PK_FGRAB = 0x1173,
        SC_DKEEP = 0x1180, SC_FGRAB = 0x1181, SC_AWAIT = 0x1182, SC_EITHER = 0x1183, SC_SEAL = 0x1184,
        D_H4 = 0x1190, D_R5 = 0x1191, D_H6 = 0x1192, D_HLOOP = 0x1193, D_RLOOP = 0x1194,
        I_H4 = 0x11A0, I_R5 = 0x11A1, I_H6 = 0x11A2,
        I_HL1 = 0x11A3, I_HL2 = 0x11A4, I_RL1 = 0x11A5, I_RL2 = 0x11A6
    };
    auto ctda = [](u8 op_, u8 flags, f32 val, u16 fn, u32 p1, u32 p2 = 0) {
        return sub("CTDA", cat({pod((u8)((op_ << 5) | flags)), Bytes(3, 0), pod(val), pod(fn), pod((u16)0), pod(p1), pod(p2),
                                pod((u32)0), pod((u32)0), pod((s32)-1)}));
    };
    auto pkdt = [](u8 type, u8 speed) {
        Bytes b(12, 0);
        b[4] = type;
        b[6] = speed;
        return b;
    };
    auto paced = [&](u8 type, u8 speed) { Bytes b = pkdt(type, speed); b[1] = 0x20; return b; }; // "Preferred Speed"
    auto psdt = []() {
        Bytes b(12, 0);
        b[0] = (u8)-1; b[1] = (u8)-1; b[2] = (u8)-1; b[3] = (u8)-1;
        return b;
    };
    auto pldt = [](s32 type, u32 form, s32 rad) { return cat({pod(type), pod(form), pod(rad)}); };
    auto ptda = [](s32 type, u32 form) { return cat({pod(type), pod(form), pod((s32)0)}); };
    auto xprm = [](f32 hx, f32 hy, f32 hz) { return cat({floats({hx, hy, hz, 0, 0, 0, 0}), pod((u32)1)}); };
    auto vmad_trig_spec = [](const char *scr, u32 qf, u32 actor_base, s32 stage, s32 prereq) {
        auto prop_obj = [](const char *n, u32 f) {
            return cat({wstr(n), pod((u8)1), pod((u8)1), vobj(f, -1)});
        };
        auto prop_int = [](const char *n, s32 v) {
            return cat({wstr(n), pod((u8)3), pod((u8)1), pod(v)});
        };
        Bytes ps = cat({prop_obj("myQuest", qf), prop_obj("triggerActor", actor_base),
                        prop_int("stage", stage), prop_int("prereqStageOPT", prereq)});
        return cat({pod((u16)5), pod((u16)2), pod((u16)1), wstr(scr), pod((u8)0), pod((u16)4), ps});
    };
    auto vmad_simple = [](const char *scr) {
        return cat({pod((u16)5), pod((u16)2), pod((u16)1), wstr(scr), pod((u8)0), pod((u16)0)});
    };

    // Synthetic PEX scripts:
    //  1. MqSpecTrig: mimics defaultSetStageTRIGSpecificActor (checks triggerActor base match + prereqStageOPT + SetStage)
    //  2. MqLoadTrig: mimics dunCGPlayerInSquareTriggerScript (sets loaded=1 in OnLoad, records entered_ok in OnTriggerEnter)
    std::vector<Obj> scripts;
    scripts.push_back(base("Form", "", {}));
    scripts.push_back(base("ActorBase", "Form", {}));
    scripts.push_back(base("ObjectReference", "Form", {}));
    scripts.push_back(base("Actor", "ObjectReference", {native_fn("GetActorBase", "ActorBase", {})}));
    scripts.push_back(base("Quest", "Form",
                           {native_fn("SetCurrentStageID", "Bool", {{"Int", "aiStageID"}}),
                            native_fn("GetStageDone", "Bool", {{"Int", "aiStage"}})}));
    {
        Obj o;
        o.name = "MqSpecTrig";
        o.parent = "ObjectReference";
        o.vars = {{"Quest", "::myQuest_var", pexb::None()}, {"ActorBase", "::triggerActor_var", pexb::None()},
                  {"Int", "::stage_var", N(0)}, {"Int", "::prereqStageOPT_var", N(-1)}};
        for (auto &pr : std::vector<std::pair<std::string, std::string>>{{"myQuest", "Quest"}, {"triggerActor", "ActorBase"},
                                                                         {"stage", "Int"}, {"prereqStageOPT", "Int"}}) {
            Prop p; p.name = pr.first; p.type = pr.second; p.flags = 7; p.autovar = "::" + pr.first + "_var";
            o.props.push_back(p);
        }
        State s;
        Fn f;
        f.name = "OnTriggerEnter";
        f.params = {{"ObjectReference", "akActionRef"}};
        f.locals = {{"Actor", "::act"}, {"ActorBase", "::ab"}, {"Bool", "::eq"}, {"Bool", "::ok"}, {"Bool", "::pre"}};
        // if (akActionRef as Actor).GetActorBase() == triggerActor:
        //   if prereqStageOPT < 0 || myQuest.GetStageDone(prereqStageOPT): myQuest.SetStage(stage)
        f.code = {
            op(pex::OP_CAST, {I("::act"), I("akActionRef")}),                             // 0
            call(CALLMETHOD, {I("GetActorBase"), I("::act"), I("::ab")}, {}),             // 1
            op(pex::OP_CMP_EQ, {I("::eq"), I("::ab"), I("::triggerActor_var")}),          // 2
            op(pex::OP_JMPF, {I("::eq"), N(7)}),                                          // 3 -> 10 (ret)
            op(pex::OP_CMP_LT, {I("::pre"), I("::prereqStageOPT_var"), N(0)}),            // 4
            op(pex::OP_JMPT, {I("::pre"), N(4)}),                                         // 5 -> 9 (SetStage)
            call(CALLMETHOD, {I("GetStageDone"), I("::myQuest_var"), I("::pre")}, {I("::prereqStageOPT_var")}),  // 6
            op(pex::OP_JMPF, {I("::pre"), N(3)}),                                         // 7 -> 10
            op(pex::OP_NOP, {}),                                                          // 8
            call(CALLMETHOD, {I("SetCurrentStageID"), I("::myQuest_var"), I("::ok")}, {I("::stage_var")}),  // 9
            op(RET, {pexb::None()})                                                       // 10
        };
        s.fns.push_back(f);
        o.states.push_back(s);
        scripts.push_back(o);
    }
    {
        Obj o;
        o.name = "MqLoadTrig";
        o.parent = "ObjectReference";
        o.vars = {{"Int", "loaded", N(0)}, {"Int", "entered_after_load", N(0)}};
        State s;
        Fn fl;
        fl.name = "OnLoad";
        fl.code = {op(pex::OP_ASSIGN, {I("loaded"), N(1)})};
        Fn fe;
        fe.name = "OnTriggerEnter";
        fe.params = {{"ObjectReference", "akActionRef"}};
        fe.locals = {{"Bool", "::ok"}};
        fe.code = {op(pex::OP_CMP_EQ, {I("::ok"), I("loaded"), N(1)}),
                   op(pex::OP_JMPF, {I("::ok"), N(2)}),
                   op(pex::OP_ASSIGN, {I("entered_after_load"), N(1)}),
                   op(RET, {pexb::None()})};
        s.fns.push_back(fl);
        s.fns.push_back(fe);
        o.states.push_back(s);
        scripts.push_back(o);
    }

    // Synthetic ESM matching MQ101DragonAttackSceneDToKeep geometry & triggers
    Bytes stat = group(label_tag("STAT"), 0, record("STAT", 0, STAT_M, sub("EDID", zs("XMarker"))));
    Bytes acti = group(label_tag("ACTI"), 0,
                       cat({record("ACTI", 0, ACTI_TRIG, sub("EDID", zs("TriggerBox"))),
                            record("ACTI", 0, ACTI_TRIG_KW, cat({sub("EDID", zs("MqKeywordTrig")), sub("KNAM", pod((u32)KW_ONLY))})),
                            record("ACTI", 0, ACTI_TRIG_LOAD,
                                   cat({sub("EDID", zs("TriggerBoxLoad")), sub("VMAD", vmad_simple("MqLoadTrig"))}))}));
    Bytes npcs = group(label_tag("NPC_"), 0,
                       cat({record("NPC_", 0, NPC_HADVAR, cat({sub("EDID", zs("Hadvar")), sub("FULL", zs("Hadvar")), sub("KSIZ", pod((u32)1)), sub("KWDA", pod((u32)KW_ONLY))})),
                            record("NPC_", 0, NPC_RALOF, cat({sub("EDID", zs("Ralof")), sub("FULL", zs("Ralof"))})),
                            record("NPC_", 0, NPC_ALDUIN, cat({sub("EDID", zs("Alduin")), sub("FULL", zs("Alduin"))}))}));
    Bytes q = cat({sub("EDID", zs("MQ101DATest")),
                   sub("DNAM", cat({pod((u16)OSK_QUST_F_START_GAME_ENABLED), pod((u8)80), pod((u8)0), pod((u32)0), pod((u32)6)})),
                   sub("INDX", cat({pod((u16)10), pod((u8)OSK_QSTAGE_F_START_UP), pod((u8)0)})), sub("QSDT", pod((u8)0)),
                   sub("INDX", cat({pod((u16)151), pod((u8)0), pod((u8)0)})), sub("QSDT", pod((u8)0)),
                   sub("INDX", cat({pod((u16)158), pod((u8)0), pod((u8)0)})), sub("QSDT", pod((u8)0)),
                   sub("INDX", cat({pod((u16)190), pod((u8)0), pod((u8)0)})), sub("QSDT", pod((u8)0)),
                   sub("INDX", cat({pod((u16)192), pod((u8)0), pod((u8)0)})), sub("QSDT", pod((u8)0)),
                   sub("INDX", cat({pod((u16)200), pod((u8)0), pod((u8)0)})), sub("QSDT", pod((u8)0)),
                   sub("ANAM", pod((u32)3)),
                   sub("ALST", pod((u32)0)), sub("ALID", zs("Hadvar")), sub("FNAM", pod((u32)0)), sub("ALFR", pod((u32)REF_HADVAR)), sub("ALED", {}),
                   sub("ALST", pod((u32)1)), sub("ALID", zs("Ralof")), sub("FNAM", pod((u32)0)), sub("ALFR", pod((u32)REF_RALOF)), sub("ALED", {}),
                   sub("ALST", pod((u32)2)), sub("ALID", zs("Alduin")), sub("FNAM", pod((u32)0)), sub("ALFR", pod((u32)REF_ALDUIN)), sub("ALED", {})});
    Bytes qust = group(label_tag("QUST"), 0, record("QUST", 0, Q_DA, q));

    // Packages: Escort (wait=750, behind=500 -> MARK_ESCORT rad=150), Travel Hadvar->F, Travel Ralof->F, FlightGrab->BAIT
    Bytes p_escort = record("PACK", 0, PK_ESCORT,
                            cat({sub("EDID", zs("TestHadvarEscort")), sub("PKDT", paced(18, 1)), sub("PSDT", psdt()),
                                 sub("PKCU", cat({pod((u32)6), pod((u32)0), pod((u32)0)})),
                                 sub("ANAM", zs("SingleRef")), sub("PTDA", ptda(0, OSK_PLAYER_REF)),
                                 sub("ANAM", zs("Location")), sub("PLDT", pldt(0, MARK_ESCORT, 150)),
                                 sub("ANAM", zs("Float")), sub("CNAM", pod(750.f)),
                                 sub("ANAM", zs("Float")), sub("CNAM", pod(120.f)),
                                 sub("ANAM", zs("Float")), sub("CNAM", pod(256.f)),
                                 sub("ANAM", zs("Float")), sub("CNAM", pod(500.f)),
                                 sub("XNAM", {}), sub("ANAM", zs("Procedure")), sub("PNAM", zs("Escort")),
                                 sub("PKC2", pod((u8)0)), sub("PKC2", pod((u8)1)), sub("PKC2", pod((u8)2)),
                                 sub("PKC2", pod((u8)3)), sub("PKC2", pod((u8)4)), sub("PKC2", pod((u8)5))}));
    Bytes p_hf = record("PACK", 0, PK_HADVAR_F,
                        cat({sub("EDID", zs("TestHadvarF")), sub("PKDT", pkdt(18, 2)), sub("PSDT", psdt()),
                             sub("PKCU", cat({pod((u32)1), pod((u32)0), pod((u32)0)})),
                             sub("ANAM", zs("Location")), sub("PLDT", pldt(0, MARK_HADVAR_F, 105)),
                             sub("XNAM", {}), sub("ANAM", zs("Procedure")), sub("PNAM", zs("Travel")),
                             sub("PKC2", pod((u8)0))}));
    Bytes p_rf = record("PACK", 0, PK_RALOF_F,
                        cat({sub("EDID", zs("TestRalofF")), sub("PKDT", pkdt(18, 2)), sub("PSDT", psdt()),
                             sub("PKCU", cat({pod((u32)1), pod((u32)0), pod((u32)0)})),
                             sub("ANAM", zs("Location")), sub("PLDT", pldt(0, MARK_RALOF_F, 105)),
                             sub("XNAM", {}), sub("ANAM", zs("Procedure")), sub("PNAM", zs("Travel")),
                             sub("PKC2", pod((u8)0))}));
    Bytes p_fg = record("PACK", 0, PK_FGRAB,
                        cat({sub("EDID", zs("TestFlightGrab")), sub("PKDT", pkdt(18, 2)), sub("PSDT", psdt()),
                             sub("PKCU", cat({pod((u32)1), pod((u32)0), pod((u32)0)})),
                             sub("ANAM", zs("SingleRef")), sub("PTDA", ptda(0, MARK_BAIT)),
                             sub("XNAM", {}), sub("ANAM", zs("Procedure")), sub("PNAM", zs("FlightGrab")),
                             sub("PKC2", pod((u8)0))}));
    Bytes packs = group(label_tag("PACK"), 0, cat({p_escort, p_hf, p_rf, p_fg}));

    // Dialogue topics for Hadvar/Ralof talk + looping Phase 7
    auto dial = [&](u32 id, const char *edid) {
        return record("DIAL", 0, id,
                      cat({sub("EDID", zs(edid)), sub("PNAM", pod(50.f)), sub("QNAM", pod((u32)Q_DA)),
                           sub("DATA", cat({pod((u8)0), pod((u8)OSK_DIAL_CAT_SCENE), pod((u16)0)})),
                           sub("SNAM", Bytes{'S', 'C', 'E', 'N'})}));
    };
    auto info = [](u32 id, const char *txt, u16 fl) {
        return record("INFO", 0, id,
                      cat({sub("ENAM", cat({pod(fl), pod((u16)0)})),
                           sub("TRDT", cat({pod((u32)0), pod((u32)50), pod((u32)0), pod((u8)1), Bytes(3, 0), pod((u32)0), pod((u8)0), Bytes(3, 0)})),
                           sub("NAM1", zs(txt))}));
    };
    Bytes dgroup = group(label_tag("DIAL"), 0, cat({
        dial(D_H4, "MqH4"), group(D_H4, esm::GRP_TOPIC_CHILDREN, info(I_H4, "Ralof!", 0)),
        dial(D_R5, "MqR5"), group(D_R5, esm::GRP_TOPIC_CHILDREN, info(I_R5, "Hadvar!", 0)),
        dial(D_H6, "MqH6"), group(D_H6, esm::GRP_TOPIC_CHILDREN, info(I_H6, "Come with me!", 0)),
        dial(D_HLOOP, "MqHLoop"), group(D_HLOOP, esm::GRP_TOPIC_CHILDREN,
                                        cat({info(I_HL1, "Inside the keep!", OSK_INFO_F_RANDOM),
                                             info(I_HL2, "Follow me!", OSK_INFO_F_RANDOM | OSK_INFO_F_RANDOM_END)})),
        dial(D_RLOOP, "MqRLoop"), group(D_RLOOP, esm::GRP_TOPIC_CHILDREN,
                                        cat({info(I_RL1, "This way!", OSK_INFO_F_RANDOM),
                                             info(I_RL2, "Into the keep!", OSK_INFO_F_RANDOM | OSK_INFO_F_RANDOM_END)}))
    }));

    // Scene SC_DKEEP:
    //  Phase 0..2: start cond GetStageDone(Q_DA, 190) != 1 (all skipped when 190 is already done!)
    //  Phase 3: done cond GetStageDone(Q_DA, 190) == 1 AND GetStageDone(Q_DA, 192) == 1
    //  Phase 4..6: Hadvar & Ralof travel to MarkerF (Start=4, End=6) + alternating dialogue lines
    //  Phase 7: looping Hadvar & Ralof lines (OSK_SCEN_AF_LOOPING, DMIN=2.0, DMAX=3.0), done cond Stage 200 == 1
    //  Action 1 (Package PK_ESCORT) has Start=0, End=3 -> tests skipped-phase spanning action startup!
    Bytes not190 = ctda(OSK_COND_NE, 0, 1.f, OSK_CF_GET_STAGE_DONE, Q_DA, 190);
    Bytes done3 = cat({ctda(OSK_COND_EQ, 0, 1.f, OSK_CF_GET_STAGE_DONE, Q_DA, 190),
                       ctda(OSK_COND_EQ, 0, 1.f, OSK_CF_GET_STAGE_DONE, Q_DA, 192)});
    Bytes done7 = ctda(OSK_COND_EQ, 0, 1.f, OSK_CF_GET_STAGE_DONE, Q_DA, 200);
    auto phase = [](const char *name, Bytes start_c, Bytes done_c) {
        return cat({sub("HNAM", {}), sub("NAM0", zs(name)), start_c, sub("NEXT", {}), done_c, sub("NEXT", {}), sub("HNAM", {})});
    };
    auto act_pkg = [](s32 alias, u32 idx, u32 sp, u32 ep, u32 pk) {
        return cat({sub("ANAM", pod((u16)OSK_SCEN_ACT_PACKAGE)), sub("ALID", pod(alias)), sub("INAM", pod(idx)),
                    sub("FNAM", pod((u32)0)), sub("SNAM", pod(sp)), sub("ENAM", pod(ep)), sub("PNAM", pod(pk)), sub("ANAM", {})});
    };
    auto act_dlg = [](s32 alias, u32 idx, u32 fl, u32 sp, u32 ep, u32 top, f32 dmin, f32 dmax) {
        return cat({sub("ANAM", pod((u16)OSK_SCEN_ACT_DIALOGUE)), sub("ALID", pod(alias)), sub("INAM", pod(idx)),
                    sub("FNAM", pod(fl)), sub("SNAM", pod(sp)), sub("ENAM", pod(ep)), sub("DATA", pod(top)),
                    sub("DMIN", pod(dmin)), sub("DMAX", pod(dmax)), sub("ANAM", {})});
    };
    Bytes sc_dkeep = record("SCEN", 0, SC_DKEEP, cat({
        sub("EDID", zs("TestSceneDToKeep")), sub("FNAM", pod((u32)0)),
        phase("P0", not190, {}), phase("P1", not190, {}), phase("P2", not190, {}),
        phase("P3", {}, done3), phase("P4", {}, {}), phase("P5", {}, {}), phase("P6", {}, {}),
        phase("P7", {}, done7),
        sub("ALID", pod((u32)0)), sub("LNAM", pod((u32)0)),
        sub("ALID", pod((u32)1)), sub("LNAM", pod((u32)0)),
        act_pkg(0, 1, 0, 3, PK_ESCORT),
        act_pkg(0, 2, 4, 6, PK_HADVAR_F),
        act_pkg(1, 3, 4, 6, PK_RALOF_F),
        act_dlg(0, 4, 0x8000u, 4, 4, D_H4, 1.f, 2.f),
        act_dlg(1, 5, 0x8000u, 5, 5, D_R5, 1.f, 2.f),
        act_dlg(0, 6, 0x8000u, 6, 6, D_H6, 1.f, 2.f),
        act_dlg(0, 7, OSK_SCEN_AF_LOOPING | 0x28000u, 7, 7, D_HLOOP, 2.f, 3.f),
        act_dlg(1, 8, OSK_SCEN_AF_LOOPING | 0x28000u, 7, 7, D_RLOOP, 2.f, 3.f),
        sub("PNAM", pod((u32)Q_DA))
    }));
    Bytes sc_fgrab = record("SCEN", 0, SC_FGRAB, cat({
        sub("EDID", zs("TestSceneFlightGrab")), sub("FNAM", pod((u32)0)),
        phase("P0", {}, {}),
        sub("ALID", pod((u32)2)), sub("LNAM", pod((u32)0)),
        act_pkg(2, 1, 0, 0, PK_FGRAB),
        sub("PNAM", pod((u32)Q_DA))
    }));
    // waits for the player next to Hadvar, or for stage 210 (CWSiegeDefenderStartingScene), and for something of its own
    Bytes sc_await = record("SCEN", 0, SC_AWAIT, cat({
        sub("EDID", zs("TestSceneAwaitsPlayer")), sub("FNAM", pod((u32)0)),
        phase("P0", {}, cat({ctda(OSK_COND_LT, OSK_COND_F_OR, 1500.f, OSK_CF_GET_DISTANCE, REF_HADVAR),
                             ctda(OSK_COND_EQ, 0, 1.f, OSK_CF_GET_STAGE_DONE, Q_DA, 210)})),
        sub("ALID", pod((u32)0)), sub("LNAM", pod((u32)0)),
        sub("PNAM", pod((u32)Q_DA))
    }));
    // has another way on besides the stage, one that never comes (an action that does not end): the safety net holds
    Bytes sc_either = record("SCEN", 0, SC_EITHER, cat({
        sub("EDID", zs("TestSceneStageOrAction")), sub("FNAM", pod((u32)0)),
        phase("P0", {}, cat({ctda(OSK_COND_EQ, OSK_COND_F_OR, 1.f, OSK_CF_GET_STAGE_DONE, Q_DA, 210),
                             ctda(OSK_COND_EQ, 0, 1.f, OSK_CF_IS_SCENE_ACTION_COMPLETE, SC_EITHER, 9)})),
        sub("ALID", pod((u32)0)), sub("LNAM", pod((u32)0)),
        sub("PNAM", pod((u32)Q_DA))
    }));
    // waits for what a thing's script says of it (Nchardak's sealed door): that is the player's doing too
    Bytes sc_seal = record("SCEN", 0, SC_SEAL, cat({
        sub("EDID", zs("TestSceneSealedDoor")), sub("FNAM", pod((u32)0)),
        phase("P0", {}, cat({ctda(OSK_COND_EQ, 0, 0.f, OSK_CF_GET_VM_SCRIPT_VARIABLE, TRIG_ONLOAD, 0), sub("CIS2", zs("loaded"))})),
        sub("ALID", pod((u32)0)), sub("LNAM", pod((u32)0)),
        sub("PNAM", pod((u32)Q_DA))
    }));
    Bytes sgroup = group(label_tag("SCEN"), 0, cat({sc_dkeep, sc_fgrab, sc_await, sc_either, sc_seal}));

    // World: exact Helgen coordinates for Hadvar failsafe, Stage 192 rotated box, Escort goal, MarkerF, Ralof!
    Bytes pcell = record("CELL", esm::REC_PERSISTENT, WCELL_M, cat({sub("DATA", pod((u16)0))}));
    Bytes r_hadvar = record("ACHR", esm::REC_PERSISTENT, REF_HADVAR,
                            cat({sub("NAME", pod((u32)NPC_HADVAR)), sub("DATA", floats({18300.f, -78570.f, 8352.f, 0, 0, 0}))}));
    Bytes r_ralof = record("ACHR", esm::REC_PERSISTENT, REF_RALOF,
                           cat({sub("NAME", pod((u32)NPC_RALOF)), sub("DATA", floats({15451.f, -79968.f, 8188.f, 0, 0, 0}))}));
    Bytes r_alduin = record("ACHR", esm::REC_PERSISTENT, REF_ALDUIN,
                            cat({sub("NAME", pod((u32)NPC_ALDUIN)), sub("DATA", floats({16500.f, -79000.f, 9200.f, 0, 0, 0}))}));
    Bytes m_esc = record("REFR", esm::REC_PERSISTENT, MARK_ESCORT,
                         cat({sub("NAME", pod((u32)STAT_M)), sub("DATA", floats({16897.f, -78566.f, 8191.f, 0, 0, 0}))}));
    Bytes m_hf = record("REFR", esm::REC_PERSISTENT, MARK_HADVAR_F,
                        cat({sub("NAME", pod((u32)STAT_M)), sub("DATA", floats({16024.f, -79220.f, 8196.f, 0, 0, 0}))}));
    Bytes m_rf = record("REFR", esm::REC_PERSISTENT, MARK_RALOF_F,
                        cat({sub("NAME", pod((u32)STAT_M)), sub("DATA", floats({15756.f, -79164.f, 8202.f, 0, 0, 0}))}));
    Bytes m_bait = record("REFR", esm::REC_PERSISTENT, MARK_BAIT,
                          cat({sub("NAME", pod((u32)STAT_M)), sub("DATA", floats({16100.f, -79100.f, 8300.f, 0, 0, 0}))}));
    // Non-persistent TRIG-only volumes (NOT in REFL!) in temporary exterior cell:
    //  - TRIG_192: rotated box (rotZ = 5.883 rad, same as dunCGsetStage192REF 0x0010D966)
    //  - TRIG_158: prereq-gated NPC trigger (prereq=151, stage=158, Hadvar)
    //  - TRIG_ONLOAD: TRIG-only volume testing OnLoad before OnTriggerEnter
    Bytes ecell = record("CELL", 0, WCELL_M + 1, cat({sub("DATA", pod((u16)0)), sub("XCLC", cat({pod((s32)4), pod((s32)-20), pod((u32)0)}))}));
    Bytes t_192 = record("REFR", 0, TRIG_192,
                         cat({sub("VMAD", vmad_trig_spec("MqSpecTrig", Q_DA, NPC_HADVAR, 192, -1)),
                              sub("NAME", pod((u32)ACTI_TRIG)), sub("XPRM", xprm(238.f, 572.f, 256.f)),
                              sub("DATA", floats({17683.f, -78271.f, 8352.f, 0, 0, 5.883f}))}));
    Bytes t_158 = record("REFR", 0, TRIG_158,
                         cat({sub("VMAD", vmad_trig_spec("MqSpecTrig", Q_DA, NPC_HADVAR, 158, 151)),
                              sub("NAME", pod((u32)ACTI_TRIG)), sub("XPRM", xprm(224.f, 64.f, 272.f)),
                              sub("DATA", floats({17968.f, -80528.f, 8352.f, 0, 0, 0.f}))}));
    Bytes t_load = record("REFR", 0, TRIG_ONLOAD,
                          cat({sub("NAME", pod((u32)ACTI_TRIG_LOAD)), sub("XPRM", xprm(128.f, 128.f, 256.f)),
                               sub("DATA", floats({15488.f, -79504.f, 8200.f, 0, 0, 0.f}))}));
    Bytes t_kw = record("REFR", 0, TRIG_KW, cat({sub("NAME", pod((u32)ACTI_TRIG_KW)), sub("XPRM", xprm(128.f, 128.f, 256.f)), sub("DATA", floats({17000.f, -81000.f, 8200.f, 0, 0, 0.f}))}));
    Bytes t_all = record("REFR", 0, TRIG_ALL, cat({sub("NAME", pod((u32)ACTI_TRIG)), sub("XPRM", xprm(128.f, 128.f, 256.f)), sub("DATA", floats({17000.f, -81000.f, 8200.f, 0, 0, 0.f}))}));
    Bytes pchildren = group(WCELL_M, esm::GRP_CELL_CHILDREN,
                            group(WCELL_M, esm::GRP_CELL_PERSISTENT, cat({r_hadvar, r_ralof, r_alduin, m_esc, m_hf, m_rf, m_bait})));
    Bytes echildren = group(WCELL_M + 1, esm::GRP_CELL_CHILDREN,
                            group(WCELL_M + 1, esm::GRP_CELL_TEMPORARY, cat({t_192, t_158, t_load, t_kw, t_all})));
    Bytes block = group(grid_label(4, -20), esm::GRP_EXTERIOR_BLOCK,
                        group(grid_label(4, -20), esm::GRP_EXTERIOR_SUBBLOCK, cat({ecell, echildren})));
    Bytes wrld = record("WRLD", 0, 0x3C, sub("EDID", zs("Tamriel")));
    Bytes wgroup = group(label_tag("WRLD"), 0, cat({wrld, group(0x3C, esm::GRP_WORLD_CHILDREN, cat({pcell, pchildren, block}))}));
    Bytes plugin = cat({tes4(esm::REC_MASTER, {}), stat, acti, npcs, qust, packs, dgroup, sgroup, wgroup});

    esm::LoadOrder lo;
    std::string err;
    CHECK(lo.add_bytes("mq101.esm", std::move(plugin), &err) && lo.build(&err));
    rec::Result rr;
    rec::Options ro;
    CHECK(rec::convert_records(lo, nullptr, ro, rr, &err));
    ai::Result ar;
    CHECK(ai::convert_ai(lo, ar, &err));
    script::Compiler comp;
    for (auto &sc : scripts) {
        pexb::Writer w;
        auto bytes = w.build(sc);
        auto f = std::make_unique<pex::File>();
        CHECK(pex::parse(bytes.data(), bytes.size(), *f, &err));
        comp.add(std::move(f));
    }
    CHECK(comp.compile(&err));
    script::VmadStats vs;
    std::vector<u8> bind_blob = script::build_bindings(lo, comp, vs);
    std::map<u32, const script::ClassInfo *> by_id;
    for (auto *c : comp.classes()) by_id[c->name_id] = c;
    std::vector<u8> index = comp.index_payload();

    std::vector<u8> vm_mem(2u << 20), qs_mem;
    OskQuestVmUser vmu{};
    OskScriptConfig vc{};
    vc.mem = vm_mem.data();
    vc.mem_size = vm_mem.size();
    vc.max_instances = 64;
    vc.max_stacks = 16;
    vc.max_strings = 256;
    vc.max_arrays = 16;
    vc.load_class = [](void *u, u32 name, u64, u32 *sz) -> const void * {
        auto *m = (std::map<u32, const script::ClassInfo *> *)u;
        auto it = m->find(name);
        if (it == m->end()) return nullptr;
        *sz = (u32)it->second->payload.size();
        return it->second->payload.data();
    };
    vc.loader_user = &by_id;
    vc.form_is_a = osk_quest_vm_form_is_a;
    vc.attach_on_demand = osk_quest_vm_attach_on_demand;
    vc.host_user = &vmu;
    OskScriptVM *vm = osk_script_vm_create(&vc, index.data(), (u32)index.size());
    CHECK(vm != nullptr);

    auto find_tab = [&](const std::vector<world::Payload> &pl, const char *tag4) -> const void * {
        u64 k = rec::table_key(OSK_FOURCC(tag4[0], tag4[1], tag4[2], tag4[3]));
        for (const auto &p : pl) if (p.key == k) return p.bytes.data();
        return nullptr;
    };
    MqLineLog log;
    OskQuestConfig qc;
    osk_quest_default_config(&qc);
    qc.vm = vm;
    qc.bindings = bind_blob.data();
    qc.tables.qust = find_tab(rr.payloads, "QUST");
    qc.tables.strp = find_tab(rr.payloads, "STRP");
    qc.tables.strd = find_tab(rr.payloads, "STRD");
    qc.tables.refl = find_tab(rr.payloads, "REFL");
    qc.tables.fdir = find_tab(rr.payloads, "FDIR");
    qc.tables.npc  = find_tab(rr.payloads, "NPC_");
    qc.tables.cndp = find_tab(rr.payloads, "CNDP");
    qc.tables.qcnd = find_tab(rr.payloads, "QCND");
    qc.tables.dial = find_tab(rr.payloads, "DIAL");
    qc.tables.info = find_tab(rr.payloads, "INFO");
    qc.tables.scen = find_tab(rr.payloads, "SCEN");
    qc.tables.scax = find_tab(rr.payloads, "SCAX");
    qc.tables.pkai = find_tab(ar.payloads, "PKAI");
    qc.tables.aicn = find_tab(ar.payloads, "AICN");
    qc.tables.scap = find_tab(ar.payloads, "SCAP");
    qc.tables.trig = find_tab(ar.payloads, "TRIG");
    qc.tables.trkw = find_tab(ar.payloads, "TRKW");
    qc.tables.aref = find_tab(ar.payloads, "AREF");
    qc.max_refs = 64;
    qc.max_values = 256;
    qc.scene_phase_timeout = 20.f;
    qc.hooks.scene_line = mq_scene_line;
    qc.hooks.user = &log;
    qs_mem.resize(osk_quest_sys_mem_size(&qc));
    qc.mem = qs_mem.data();
    qc.mem_size = qs_mem.size();
    OskQuestSys *qs = osk_quest_sys_create(&qc);
    CHECK(qs != nullptr);
    vmu.sys = qs;

    auto step = [&](int frames) {
        for (int i = 0; i < frames; i++) {
            osk_quest_sys_update(qs, 1.f / 60.f, 0);
            log.clock += 1.f / 60.f;
        }
    };

    // TRIG_ONLOAD is a non-persistent base-scripted ACTI (TRIG + OSK_REFL_BASE_SCRIPT), and OnLoad MUST fire before OnTriggerEnter!
    CHECK((osk_q_refl(qs, TRIG_ONLOAD) == nullptr || (osk_q_refl(qs, TRIG_ONLOAD)->flags & OSK_REFL_BASE_SCRIPT)) &&
          osk_q_trig_row(qs, TRIG_ONLOAD) >= 0);
    osk_quest_sys_set_player(qs, (const f32[3]){15488.f, -79504.f, 8200.f}, 0x3C, 0);
    step(30);
    {
        OskScriptValue vl{}, ve{};
        CHECK(osk_script_form_get_var(vm, TRIG_ONLOAD, 0, osk_script_name(vm, "loaded"), &vl) == OSK_OK && vl.v.i == 1);
        CHECK(osk_script_form_get_var(vm, TRIG_ONLOAD, 0, osk_script_name(vm, "entered_after_load"), &ve) == OSK_OK && ve.v.i == 1);
    }

    auto place_ref = [&](u32 ref, const f32 pos[3], u32 w, u32 c) {
        RefState *r = osk_q_ref(qs, ref, 1);
        CHECK(r != nullptr);
        if (!r) return;
        std::memcpy(r->pos, pos, 12);
        std::memset(r->rot, 0, 12);
        r->world = w;
        r->cell = c;
        r->flags = RS_PLACE_NEXT(r->flags | RS_MOVED);
    };

    // Subtest A: Skipped Phases 0..2 still start spanning PK_ESCORT (Start=0, End=3), AND NPC-specific prereq-gated
    // trigger (TRIG_158, prereq=151) crossed by Hadvar before Stage 151 sets fires as soon as Stage 151 is set!
    {
        const f32 p_before[3] = {17968.f, -80528.f, 8352.f}, p_after[3] = {17968.f, -80200.f, 8352.f};
        osk_quest_set_stage(qs, Q_DA, 190);  // Stage 190 already done BEFORE SceneDToKeep starts!
        CHECK(osk_quest_scene_start(qs, SC_DKEEP) == 1);
        // Place player genuinely BEHIND Hadvar (east at 19800) so Hadvar waits on Escort
        osk_quest_sys_set_player(qs, (const f32[3]){19800.f, -78570.f, 8352.f}, 0x3C, 0);
        step(10);
        // Phases 0..2 were skipped (Stage 190 done), yet Phase 3 STILL started Action 1 (PK_ESCORT, Start=0, End=3)!
        CHECK(osk_quest_ai_current_package(qs, REF_HADVAR) == PK_ESCORT);
        // Move Hadvar across TRIG_158 while Stage 151 is NOT done yet, then past it
        place_ref(REF_HADVAR, p_before, 0x3C, 0);
        step(25);
        CHECK(!osk_quest_stage_done(qs, Q_DA, 158));
        place_ref(REF_HADVAR, p_after, 0x3C, 0);
        step(25);
        // Now set Stage 151 -> pending NPC trigger fires with akActionRef=Hadvar and sets Stage 158!
        osk_quest_set_stage(qs, Q_DA, 151);
        step(10);
        CHECK(osk_quest_stage_done(qs, Q_DA, 158));
    }

    // A volume that asks for a keyword (ACTI KNAM: the box before the lever in Dustman's Cairn) takes only who has it.
    {
        const f32 in[3] = {17000.f, -81000.f, 8210.f}, out[3] = {17000.f, -82500.f, 8210.f};
        auto inside = [&](u32 trig, u32 ref) { u32 got[8], n = osk_quest_triggers_at(qs, ref, got, 8); for (u32 i = 0; i < n; i++) if (got[i] == trig) return true; return false; };
        osk_quest_sys_set_player(qs, in, 0x3C, 0);
        step(30);
        CHECK(inside(TRIG_ALL, OSK_PLAYER_REF) && !inside(TRIG_KW, OSK_PLAYER_REF));
        place_ref(REF_HADVAR, out, 0x3C, 0);
        step(25);
        place_ref(REF_HADVAR, in, 0x3C, 0);
        step(25);
        CHECK(inside(TRIG_KW, REF_HADVAR));
        // what somebody conjured walks into one like anyone, and leaves it when it is gone (Faralda's test: an atronach)
        const u32 conj = 0xFF800001u;
        osk_quest_conjured(qs, conj, NPC_HADVAR);
        place_ref(conj, in, 0x3C, 0);
        step(25);
        CHECK(inside(TRIG_KW, conj) && inside(TRIG_ALL, conj));
        osk_quest_conjured(qs, conj, 0);
        CHECK(!inside(TRIG_KW, conj) && !inside(TRIG_ALL, conj));
        // a dead body that falls or is dragged into one sets it off (the trap door of Vahlok's tomb), and leaves it again
        const u32 body = 0xFF800003u;
        place_ref(body, out, 0x3C, 0);
        osk_q_ref(qs, body, 1)->flags |= RS_DEAD;
        CHECK(osk_quest_ref_dead(qs, body) && !inside(TRIG_ALL, body));
        place_ref(body, in, 0x3C, 0);
        osk_quest_body_moves(qs, body);
        CHECK(inside(TRIG_ALL, body));
        place_ref(body, out, 0x3C, 0);
        osk_quest_body_moves(qs, body);
        CHECK(!inside(TRIG_ALL, body));
    }

    // Subtest B: Escort waiting when player is behind vs running when player is PAST goal in Keep courtyard!
    {
        const f32 h_start[3] = {18300.f, -78570.f, 8352.f};
        place_ref(REF_HADVAR, h_start, 0x3C, 0);
        // Player behind Hadvar (east at 19800, d=1500 > 750, cos=-1.0): Hadvar MUST wait and not reach Stage 192
        osk_quest_sys_set_player(qs, (const f32[3]){19800.f, -78570.f, 8352.f}, 0x3C, 0);
        step(120);
        f32 hp[3];
        CHECK(osk_quest_ref_position(qs, REF_HADVAR, hp, nullptr, nullptr) && hp[0] > 18150.f);
        CHECK(!osk_quest_stage_done(qs, Q_DA, 192));
        // The leader's pace (the original's 0x5bf8a0, 0x71b7a0): his package's, a jog of 268 a second; a walk once they fall back beyond two
        // thirds of the 750 he waits at; a run only when he has more than 500 farther to go than they
        {
            const f32 far_back[3] = {24000.f, -78570.f, 8352.f}; // (well before the place that ends it)
            auto lead = [&](f32 x, f32 y, f32 secs, u8 *speed) { // the player there: how far he goes
                f32 p0[3], p1[3];
                place_ref(REF_HADVAR, far_back, 0x3C, 0);
                osk_quest_sys_set_player(qs, (const f32[3]){x, y, 8352.f}, 0x3C, 0);
                step(75); // (he looks round for them once a second)
                osk_quest_ref_position(qs, REF_HADVAR, p0, nullptr, nullptr);
                osk_quest_sys_set_player(qs, (const f32[3]){p0[0] + x - far_back[0], y, 8352.f}, 0x3C, 0);
                step((int)(60.f * secs));
                osk_quest_ref_position(qs, REF_HADVAR, p1, nullptr, nullptr);
                static OskQuestAiDirective d[64];
                const u32 n = osk_quest_ai_directives(qs, d, 64);
                for (u32 i = 0; i < n; i++) if (d[i].ref == REF_HADVAR) *speed = d[i].speed;
                return std::hypotf(p1[0] - p0[0], p1[1] - p0[1]) / secs;
            };
            u8 at = 9;
            const f32 close = lead(24300.f, -78570.f, 0.5f, &at);
            CHECK(at == 1 && std::fabs(close - 268.f) < 15.f);
            const f32 lag = lead(24650.f, -78570.f, 0.5f, &at);
            CHECK(at == 0 && std::fabs(lag - 80.f) < 15.f);
            (void)lead(23900.f, -79300.f, 0.25f, &at); // (737 to his side: not behind, not ahead by much either)
            CHECK(at == 1);
            // He is caught in a hole of the ground 5400 from the end: he goes on by reckoning, and his body after him once that is 512 ahead.
            // At 5000 his way is no longer the one from place to place: that must not take him back into the hole (the heroes of Sovngarde, MQ305)
            static f32 body[3];
            static const f32 end[3] = {16897.f, -78566.f, 8352.f};
            const f32 hole[3] = {22300.f, -78570.f, 8352.f};
            std::memcpy(body, hole, sizeof body);
            OskQuestWorldFns stuck = {};
            stuck.user = qs;
            stuck.path = [](void *, u32, const f32 *, const f32 *, u32, u32, f32 (*pts)[3], u32) -> u32 {
                pts[0][0] = 19000.f, pts[0][1] = -78570.f, pts[0][2] = 8352.f;
                std::memcpy(pts[1], end, sizeof end);
                return 2;
            };
            stuck.walker = [](void *u, u32 ref, f32 *pos) -> int {
                f32 p[3];
                if (ref != REF_HADVAR || !osk_quest_ref_position((OskQuestSys *)u, ref, p, nullptr, nullptr)) return 0;
                if (std::hypotf(p[0] - body[0], p[1] - body[1]) > 512.f) std::memcpy(body, p, sizeof p);
                std::memcpy(pos, body, sizeof body);
                return 1;
            };
            osk_quest_sys_set_world_fns(qs, &stuck);
            place_ref(REF_HADVAR, hole, 0x3C, 0);
            osk_quest_sys_set_player(qs, (const f32[3]){21000.f, -78570.f, 8352.f}, 0x3C, 0);
            step(60 * 20);
            CHECK(body[0] < 21850.f);
            std::printf("  stuck at 22300: his body is at %.0f after 20 s\n", (double)body[0]);
            osk_quest_sys_set_world_fns(qs, nullptr);
            CHECK(!osk_quest_stage_done(qs, Q_DA, 192));
            place_ref(REF_HADVAR, h_start, 0x3C, 0);
        }

        // Player runs PAST the escort goal (16897, -78566) into Helgen Keep courtyard (15488, -79504):
        // (late in a game: the list of who stands in what is full of people nobody follows any more. They leave it, and
        // the volume still counts who walks in)
        for (u32 i = 0; i < OSK_Q_TRIG_IN; i++) qs->trig_in[i] = AiTrigIn{0x7F0000u + i, 0x7E0000u + i, 0, 0};
        qs->ntrig_in = OSK_Q_TRIG_IN;
        // Hadvar MUST run (speed=2), cross rotated TRIG_192 -> Stage 192 sets -> Phase 3 completes!
        osk_quest_sys_set_player(qs, (const f32[3]){15488.f, -79504.f, 8200.f}, 0x3C, 0);
        step(60 * 15);
        CHECK(osk_quest_stage_done(qs, Q_DA, 192));
        CHECK(qs->ntrig_in < OSK_Q_TRIG_IN / 2);
    }

    // Subtest C: Phases 4..6 Hadvar & Ralof travel to MarkerF & dialogue exchange -> Phase 7 looping lines!
    {
        step(60 * 25);
        // Both Hadvar and Ralof must have arrived near their MarkerF spots
        f32 hp[3], rp[3];
        CHECK(osk_quest_ref_position(qs, REF_HADVAR, hp, nullptr, nullptr));
        CHECK(osk_quest_ref_position(qs, REF_RALOF, rp, nullptr, nullptr));
        CHECK(std::hypotf(hp[0] - 16024.f, hp[1] + 79220.f) <= 150.f);
        CHECK(std::hypotf(rp[0] - 15756.f, rp[1] + 79164.f) <= 150.f);
        // Phases 4, 5, 6 dialogue lines fired in order: H4 -> R5 -> H6
        int idx_h4 = -1, idx_r5 = -1, idx_h6 = -1;
        int n_hloop = 0, n_rloop = 0;
        u32 prev_h = 0, prev_r = 0;
        bool h_repeat = false, r_repeat = false, loop_overlap = false;
        f32 last_loop_end = -10.f;
        for (size_t i = 0; i < log.evts.size(); i++) {
            const auto &ev = log.evts[i];
            if (ev.info == I_H4) idx_h4 = (int)i;
            if (ev.info == I_R5) idx_r5 = (int)i;
            if (ev.info == I_H6) idx_h6 = (int)i;
            if (ev.topic == D_HLOOP || ev.topic == D_RLOOP) {
                if (ev.t < last_loop_end - 0.05f) loop_overlap = true;
                last_loop_end = ev.t + 1.5f;
                if (ev.topic == D_HLOOP) { n_hloop++; if (prev_h == ev.info) h_repeat = true; prev_h = ev.info; }
                if (ev.topic == D_RLOOP) { n_rloop++; if (prev_r == ev.info) r_repeat = true; prev_r = ev.info; }
            }
        }
        CHECK(idx_h4 >= 0 && idx_r5 > idx_h4 && idx_h6 > idx_r5);
        // Phase 7 looping lines: both Hadvar & Ralof spoke >= 2 times, never overlapped, never repeated back-to-back!
        CHECK(n_hloop >= 2 && n_rloop >= 2 && !loop_overlap && !h_repeat && !r_repeat);
        CHECK(osk_quest_scene_playing(qs, SC_DKEEP));
        // Stage 200 completes Phase 7 and ends SC_DKEEP cleanly
        osk_quest_set_stage(qs, Q_DA, 200);
        step(10);
        CHECK(!osk_quest_scene_playing(qs, SC_DKEEP));
    }

    // Subtest D: OSK_AIPROC_FLIGHT_GRAB completes cleanly without scene phase timeout!
    {
        OskQuestQ2Stats q2_before, q2_after;
        osk_quest_q2_stats(qs, &q2_before);
        CHECK(osk_quest_scene_start(qs, SC_FGRAB) == 1);
        step(60 * 12);
        CHECK(!osk_quest_scene_playing(qs, SC_FGRAB));
        osk_quest_q2_stats(qs, &q2_after);
        CHECK(q2_after.scene_phase_timeouts == q2_before.scene_phase_timeouts);
    }

    // a phase that waits for the player waits however long he stays away, and goes on when he comes
    {
        f32 hp[3];
        CHECK(osk_quest_ref_position(qs, REF_HADVAR, hp, nullptr, nullptr));
        const f32 away[3] = {hp[0] + 20000.f, hp[1], hp[2]};
        osk_quest_sys_set_player(qs, away, 0x3C, 0);
        // one condition without its variable's name marks the whole function unknown; that must not end every other wait
        const u32 unk15 = qs->unknown_funcs[15], unk14 = qs->unknown_funcs[14];
        qs->unknown_funcs[15] = OSK_CF_GET_STAGE_DONE;
        qs->unknown_funcs[14] = OSK_CF_GET_DISTANCE;
        CHECK(osk_quest_scene_start(qs, SC_EITHER) == 1); // (the same actors: one after the other)
        step(60 * 90);
        CHECK(osk_quest_scene_start(qs, SC_AWAIT) == 1);
        step(60 * 90);
        qs->unknown_funcs[15] = unk15;
        qs->unknown_funcs[14] = unk14;
        CHECK(osk_quest_scene_playing(qs, SC_AWAIT) && !osk_quest_scene_playing(qs, SC_EITHER));
        CHECK(osk_quest_ref_position(qs, REF_HADVAR, hp, nullptr, nullptr));
        const f32 back[3] = {hp[0] + 200.f, hp[1], hp[2]};
        osk_quest_sys_set_player(qs, back, 0x3C, 0);
        step(30);
        CHECK(!osk_quest_scene_playing(qs, SC_AWAIT));
        CHECK(osk_quest_scene_start(qs, SC_SEAL) == 1);
        step(60 * 90);
        CHECK(osk_quest_scene_playing(qs, SC_SEAL));
        osk_quest_scene_stop(qs, SC_SEAL);
    }

    // Subtest E: Zero VM errors across the entire MQ101 sequence!
    OskScriptStats vst;
    osk_script_stats(vm, &vst);
    CHECK(vst.errors == 0);

    osk_quest_sys_destroy(qs);
    osk_script_vm_destroy(vm);
}

// ---------------------------------------------------------------- issue #10 / #9: non-alias force greeters, package
// conditions for the schedules, world activators the tables do not hold
namespace {
struct FgLog {
    std::vector<std::pair<u32, u32>> greets;  // (actor, topic)
};
int fg_hook(void *user, u32 actor, u32 topic) {
    ((FgLog *)user)->greets.push_back({actor, topic});
    return 1;
}
constexpr u32 FG_STONE_REF = 0xFF000801u, FG_STONE_BASE = 0x2160, FG_MOVED_REF = 0x2170;
constexpr u32 FG_VOL_BASE = 0x2180, FG_VOL_REF = 0x2190;  // an activator used through its volume, not its model
u32 fg_moved_acti(void *, u32, u32 cell, const f32[3], f32, OskQuestWorldActi *out, u32) {
    if (cell != 0x5555u) return 0;
    out[0].ref = FG_MOVED_REF;  // drawn where a script put it
    out[0].base = FG_STONE_BASE;
    out[0].pos[0] = 100.f, out[0].pos[1] = 0.f, out[0].pos[2] = 0.f;
    return 1;
}
u32 fg_world_acti(void *, u32 world, u32 cell, const f32 pos[3], f32 radius, OskQuestWorldActi *out, u32 cap) {
    if (world != 0x3C || cell || cap < 1) return 0;
    out[0].ref = FG_STONE_REF;  // a non-persistent standing stone: not in 'REFL'
    out[0].base = FG_STONE_BASE;
    out[0].pos[0] = 3000.f, out[0].pos[1] = 0.f, out[0].pos[2] = 0.f;
    return std::hypotf(pos[0] - 3000.f, pos[1]) <= radius ? 1u : 0u;
}
}  // namespace

static void test_issue10_greeters_and_world_acti() {
    enum : u32 {
        Q_GATE = 0x2100, NPC_GUARD = 0x2110, REF_GUARD = 0x2120, PK_GATE = 0x2130, PK_IDLE = 0x2131, D_GATE = 0x2140,
        WCELL_G = 0x2150, ACTI_STONE = FG_STONE_BASE, ACTI_VOL = FG_VOL_BASE
    };
    auto ctda = [](u8 op_, f32 val, u16 fn, u32 p1) {
        return sub("CTDA", cat({pod((u8)(op_ << 5)), Bytes(3, 0), pod(val), pod(fn), pod((u16)0), pod(p1), pod((u32)0),
                                pod((u32)0), pod((u32)0), pod((s32)-1)}));
    };
    auto pkdt = []() { Bytes b(12, 0); b[4] = 18; return b; };
    auto psdt = []() { Bytes b(12, 0); b[0] = b[1] = b[2] = b[3] = (u8)-1; return b; };

    std::vector<Obj> scripts;
    scripts.push_back(base("Form", "", {}));
    scripts.push_back(base("ObjectReference", "Form", {}));
    scripts.push_back(base("Actor", "ObjectReference", {}));
    scripts.push_back(base("Quest", "Form", {}));
    {
        Obj o;  // on the stone's base ACTI: OnActivate counts the uses
        o.name = "FgStone";
        o.parent = "ObjectReference";
        o.vars = {{"Int", "used", N(0)}};
        State st;
        Fn f;
        f.name = "OnActivate";
        f.params = {{"ObjectReference", "akActionRef"}};
        f.code = {op(pex::OP_IADD, {I("used"), I("used"), N(1)}), op(RET, {pexb::None()})};
        st.fns.push_back(f);
        o.states.push_back(st);
        scripts.push_back(o);
    }
    auto vmad_one = [](const char *scr) { return cat({pod((u16)5), pod((u16)2), pod((u16)1), wstr(scr), pod((u8)0), pod((u16)0)}); };

    // The gate quest: stage 0 at start, 10 opens the gate. No aliases: the guard is in none (Whiterun's gate guard).
    Bytes qust = group(label_tag("QUST"), 0,
                       record("QUST", 0, Q_GATE,
                              cat({sub("EDID", zs("FgGateQuest")),
                                   sub("DNAM", cat({pod((u16)OSK_QUST_F_START_GAME_ENABLED), pod((u8)50), pod((u8)0), pod((u32)0), pod((u32)0)})),
                                   sub("INDX", cat({pod((u16)0), pod((u8)0), pod((u8)0)})), sub("QSDT", pod((u8)0)),
                                   sub("INDX", cat({pod((u16)10), pod((u8)0), pod((u8)0)})), sub("QSDT", pod((u8)0)),
                                   sub("ANAM", pod((u32)0))})));
    // The guard's own packages: ForceGreet while GetStage(gate) < 10, then a sandbox at his post.
    Bytes p_gate = record("PACK", 0, PK_GATE,
                          cat({sub("EDID", zs("FgGateForceGreet")), sub("PKDT", pkdt()), sub("PSDT", psdt()),
                               ctda(OSK_COND_LT, 10.f, OSK_CF_GET_STAGE, Q_GATE),
                               sub("PKCU", cat({pod((u32)1), pod((u32)0), pod((u32)0)})),
                               sub("ANAM", zs("Topic")), sub("PDTO", cat({pod((u32)0), pod((u32)D_GATE)})),
                               sub("XNAM", {}), sub("ANAM", zs("Procedure")), sub("PNAM", zs("ForceGreet")), sub("PKC2", pod((u8)0))}));
    Bytes p_idle = record("PACK", 0, PK_IDLE,
                          cat({sub("EDID", zs("FgGuardSandbox")), sub("PKDT", pkdt()), sub("PSDT", psdt()),
                               sub("PKCU", cat({pod((u32)1), pod((u32)0), pod((u32)0)})),
                               sub("ANAM", zs("Location")), sub("PLDT", cat({pod((s32)12), pod((u32)0), pod((s32)300)})),
                               sub("XNAM", {}), sub("ANAM", zs("Procedure")), sub("PNAM", zs("Sandbox")), sub("PKC2", pod((u8)0))}));
    Bytes packs = group(label_tag("PACK"), 0, cat({p_gate, p_idle}));
    Bytes npcs = group(label_tag("NPC_"), 0,
                       record("NPC_", 0, NPC_GUARD, cat({sub("EDID", zs("FgGateGuard")), sub("FULL", zs("Guard")),
                                                         sub("PKID", pod((u32)PK_GATE)), sub("PKID", pod((u32)PK_IDLE))})));
    Bytes a_stone = record("ACTI", 0, ACTI_STONE, cat({sub("EDID", zs("FgStandingStone")), sub("VMAD", vmad_one("FgStone")),
                                                       sub("FULL", zs("The Warrior Stone"))}));
    // Its bounds sit 240 units up, clear of the eye; what is in the way is the XPRM volume around it.
    Bytes a_vol = record("ACTI", 0, ACTI_VOL,
                         cat({sub("EDID", zs("FgCairnDoor")), sub("VMAD", vmad_one("FgStone")), sub("FULL", zs("Cairn Door")),
                              sub("OBND", cat({pod((s16)0), pod((s16)-160), pod((s16)240), pod((s16)25), pod((s16)160),
                                               pod((s16)420)}))}));
    Bytes acti = group(label_tag("ACTI"), 0, cat({a_stone, a_vol}));
    Bytes wrld = record("WRLD", 0, 0x3C, sub("EDID", zs("Tamriel")));
    Bytes pcell = record("CELL", esm::REC_PERSISTENT, WCELL_G, cat({sub("DATA", pod((u16)0))}));
    Bytes r_guard = record("ACHR", esm::REC_PERSISTENT, REF_GUARD,
                           cat({sub("NAME", pod((u32)NPC_GUARD)), sub("DATA", floats({1000.f, 0.f, 0.f, 0, 0, 0}))}));
    Bytes r_moved = record("REFR", esm::REC_PERSISTENT, FG_MOVED_REF,
                           cat({sub("NAME", pod((u32)ACTI_STONE)), sub("DATA", floats({3000.f, 900.f, 0.f, 0, 0, 0}))}));
    Bytes r_vol = record("REFR", esm::REC_PERSISTENT, FG_VOL_REF,
                         cat({sub("NAME", pod((u32)ACTI_VOL)), sub("DATA", floats({3000.f, 1800.f, 0.f, 0, 0, 0})),
                              sub("XPRM", cat({floats({30.f, 120.f, 120.f}), floats({0.f, 0.f, 0.f}), pod(0.f), pod((u32)1)})),
                              sub("XTRI", pod((u32)15))}));
    Bytes pchildren = group(WCELL_G, esm::GRP_CELL_CHILDREN,
                            group(WCELL_G, esm::GRP_CELL_PERSISTENT, cat({r_guard, r_moved, r_vol})));
    Bytes wgroup = group(label_tag("WRLD"), 0, cat({wrld, group(0x3C, esm::GRP_WORLD_CHILDREN, cat({pcell, pchildren}))}));
    Bytes plugin = cat({tes4(esm::REC_MASTER, {}), acti, npcs, qust, packs, wgroup});

    esm::LoadOrder lo;
    std::string err;
    CHECK(lo.add_bytes("fg.esm", std::move(plugin), &err) && lo.build(&err));
    rec::Result rr;
    rec::Options ro;
    CHECK(rec::convert_records(lo, nullptr, ro, rr, &err));
    ai::Result ar;
    CHECK(ai::convert_ai(lo, ar, &err));
    script::Compiler comp;
    for (auto &sc : scripts) {
        pexb::Writer w;
        auto bytes = w.build(sc);
        auto f = std::make_unique<pex::File>();
        CHECK(pex::parse(bytes.data(), bytes.size(), *f, &err));
        comp.add(std::move(f));
    }
    CHECK(comp.compile(&err));
    script::VmadStats vs;
    std::vector<u8> bind_blob = script::build_bindings(lo, comp, vs);
    std::map<u32, const script::ClassInfo *> by_id;
    for (auto *c : comp.classes()) by_id[c->name_id] = c;
    std::vector<u8> index = comp.index_payload();
    std::vector<u8> vm_mem(2u << 20), qs_mem;
    OskQuestVmUser vmu{};
    OskScriptConfig vc{};
    vc.mem = vm_mem.data();
    vc.mem_size = vm_mem.size();
    vc.max_instances = 64;
    vc.max_stacks = 16;
    vc.max_strings = 256;
    vc.max_arrays = 16;
    vc.load_class = [](void *u, u32 name, u64, u32 *sz) -> const void * {
        auto *m = (std::map<u32, const script::ClassInfo *> *)u;
        auto it = m->find(name);
        if (it == m->end()) return nullptr;
        *sz = (u32)it->second->payload.size();
        return it->second->payload.data();
    };
    vc.loader_user = &by_id;
    vc.form_is_a = osk_quest_vm_form_is_a;
    vc.attach_on_demand = osk_quest_vm_attach_on_demand;
    vc.host_user = &vmu;
    OskScriptVM *vm = osk_script_vm_create(&vc, index.data(), (u32)index.size());
    CHECK(vm != nullptr);
    if (!vm) return;
    auto find_tab = [&](const std::vector<world::Payload> &pl, const char *t4) -> const void * {
        u64 k = rec::table_key(OSK_FOURCC(t4[0], t4[1], t4[2], t4[3]));
        for (const auto &p : pl) if (p.key == k) return p.bytes.data();
        return nullptr;
    };
    FgLog log;
    OskQuestConfig qc;
    osk_quest_default_config(&qc);
    qc.vm = vm;
    qc.bindings = bind_blob.data();
    qc.tables.qust = find_tab(rr.payloads, "QUST");
    qc.tables.strp = find_tab(rr.payloads, "STRP");
    qc.tables.refl = find_tab(rr.payloads, "REFL");
    qc.tables.fdir = find_tab(rr.payloads, "FDIR");
    qc.tables.npc = find_tab(rr.payloads, "NPC_");
    qc.tables.pkai = find_tab(ar.payloads, "PKAI");
    qc.tables.aicn = find_tab(ar.payloads, "AICN");
    qc.tables.npkg = find_tab(ar.payloads, "NPKG");
    qc.tables.actv = find_tab(ar.payloads, "ACTV");
    qc.tables.aist = find_tab(ar.payloads, "AIST");
    qc.tables.obnd = find_tab(rr.payloads, "OBND");
    qc.tables.trig = find_tab(ar.payloads, "TRIG");
    qc.max_refs = 64;
    qc.max_values = 256;
    qc.hooks.force_greet = fg_hook;
    qc.hooks.user = &log;
    qs_mem.resize(osk_quest_sys_mem_size(&qc));
    qc.mem = qs_mem.data();
    qc.mem_size = qs_mem.size();
    OskQuestSys *qs = osk_quest_sys_create(&qc);
    CHECK(qs != nullptr);
    if (!qs) { osk_script_vm_destroy(vm); return; }
    vmu.sys = qs;
    CHECK(qc.tables.npkg && qc.tables.pkai && qc.tables.actv);
    auto step = [&](int frames) { for (int i = 0; i < frames; i++) osk_quest_sys_update(qs, 1.f / 60.f, 0); };

    // Package conditions for the schedules (OskActorPackCondFn): true at stage 0, false once the gate is open.
    CHECK(osk_quest_package_conditions(qs, PK_GATE, REF_GUARD) == 1);
    CHECK(osk_quest_package_conditions(qs, PK_IDLE, REF_GUARD) == 1);
    CHECK(osk_quest_package_conditions(qs, 0xDEAD, REF_GUARD) == -1);  // unknown package: the schedule skips it

    // The player walks up to the gate: the guard (in no alias) is enrolled and force-greets with the package topic.
    osk_quest_sys_set_player(qs, (const f32[3]){2500.f, 0.f, 0.f}, 0x3C, 0);
    step(120);
    u32 known = 0;
    osk_quest_ai_greeters(qs, &known);
    CHECK(known == 1);
    CHECK(osk_quest_ai_current_package(qs, REF_GUARD) == PK_GATE);
    osk_quest_player_busy(qs, 1);  // in a forge's menu, behind which the game goes on: he comes, and waits with it
    step(60 * 20);
    CHECK(log.greets.empty());
    osk_quest_player_busy(qs, 0);
    step(60 * 20);  // he walks over (player > 256 away) and talks
    bool greeted = false;
    for (auto &g : log.greets) greeted |= g.first == REF_GUARD && g.second == D_GATE;
    CHECK(greeted);
    std::printf("issue #10: gate guard greeted %zu time(s), %u greeter(s) known\n", log.greets.size(), (unsigned)known);

    // Stage 10 (the conversation lets the player in): the condition fails, the guard is released to his schedule.
    CHECK(osk_quest_set_stage(qs, Q_GATE, 10) == 1);
    CHECK(osk_quest_package_conditions(qs, PK_GATE, REF_GUARD) == 0);
    step(120);
    CHECK(osk_quest_ai_current_package(qs, REF_GUARD) != PK_GATE);
    CHECK(osk_quest_ai_greeters(qs, nullptr) == 0);
    const size_t n_greets = log.greets.size();
    step(60 * 5);
    CHECK(log.greets.size() == n_greets);  // no second intercept

    // Issue #9: a standing stone the tables do not place: offered with its ACTV name and activated (OnActivate on the
    // base's script).
    osk_quest_set_world_acti_fn(qs, fg_world_acti, nullptr);
    osk_quest_sys_set_player(qs, (const f32[3]){2900.f, 0.f, 0.f}, 0x3C, 0);
    step(40);
    char prompt[64] = {};
    const f32 eye[3] = {2900.f, 0.f, 100.f}, fwd[3] = {1.f, 0.f, 0.f};
    CHECK(osk_quest_use_target(qs, eye, fwd, 200.f, prompt, sizeof prompt) == FG_STONE_REF);
    std::printf("issue #9: world activator prompt \"%s\"\n", prompt);
    CHECK(std::strstr(prompt, "Warrior Stone") != nullptr);
    CHECK(osk_quest_activate(qs, FG_STONE_REF, OSK_PLAYER_REF) == 1);
    step(4);
    OskScriptValue v{};
    CHECK(osk_script_form_get_var(vm, FG_STONE_REF, 0, osk_script_name(vm, "used"), &v) == OSK_OK && v.v.i == 1);
    const f32 away[3] = {0.f, 1.f, 0.f};
    CHECK(osk_quest_use_target(qs, eye, away, 200.f, nullptr, 0) == 0);  // looking elsewhere

    // An activator whose model stands clear of the eye (dunVolunruudDoorActivator: its bounds begin 112 units off the
    // floor) is still used from in front of it, through the volume it was drawn with. Without that the Volunruud
    // ceremonial doors offer nothing and the quest cannot go on.
    osk_quest_sys_set_player(qs, (const f32[3]){2900.f, 1800.f, 0.f}, 0x3C, 0);
    step(40);
    const f32 eyev[3] = {2900.f, 1800.f, 100.f};  // below the bounds (z 240..420), inside the volume (z -120..120)
    char vprompt[64] = {};
    CHECK(osk_quest_use_target(qs, eyev, fwd, 200.f, vprompt, sizeof vprompt) == FG_VOL_REF);
    std::printf("volunruud: activator through its volume, prompt \"%s\"\n", vprompt);
    CHECK(std::strstr(vprompt, "Cairn Door") != nullptr);
    CHECK(osk_quest_activate(qs, FG_VOL_REF, OSK_PLAYER_REF) == 1);
    const f32 upfwd[3] = {0.f, 0.f, 1.f};
    CHECK(osk_quest_use_target(qs, eyev, upfwd, 200.f, nullptr, 0) != FG_VOL_REF);  // the volume is not aimed at
    // One the tables do hold, taken by a script into another cell (a stone of Barenziah, into the Thalmor Embassy): to be
    // used there, and no longer where it was.
    const f32 eye1[3] = {2900.f, 900.f, 100.f};
    osk_quest_set_world_acti_fn(qs, nullptr, nullptr);
    osk_quest_sys_set_player(qs, (const f32[3]){0.f, 0.f, 0.f}, 0, 0x5555u);
    step(40);
    osk_quest_sys_set_player(qs, (const f32[3]){2900.f, 900.f, 0.f}, 0x3C, 0);
    step(40);
    CHECK(osk_quest_use_target(qs, eye1, fwd, 200.f, nullptr, 0) == FG_MOVED_REF);
    osk_quest_set_world_acti_fn(qs, fg_moved_acti, nullptr);
    osk_quest_put_ref(qs, FG_MOVED_REF, (const f32[3]){100.f, 0.f, 0.f}, 0.f, 0, 0x5555u);
    osk_quest_sys_set_player(qs, (const f32[3]){0.f, 0.f, 0.f}, 0, 0x5555u);
    step(40);
    const f32 eye2[3] = {0.f, 0.f, 100.f};
    CHECK(osk_quest_use_target(qs, eye2, fwd, 200.f, prompt, sizeof prompt) == FG_MOVED_REF);
    osk_quest_sys_set_player(qs, (const f32[3]){2900.f, 900.f, 0.f}, 0x3C, 0);
    step(40);
    CHECK(osk_quest_use_target(qs, eye1, fwd, 200.f, nullptr, 0) == 0);
    osk_quest_set_world_acti_fn(qs, nullptr, nullptr);

    OskScriptStats vst;
    osk_script_stats(vm, &vst);
    CHECK(vst.errors == 0);
    osk_quest_sys_destroy(qs);
    osk_script_vm_destroy(vm);
}

// Skyrim LE parity (Wave 1): KV removal, the save's extension chunks and extra layer, text tags, conditions
static std::vector<u8> g_xsaved;
static int g_xloads, g_xresets;
static u32 x_save(void *, void *out, u32 cap) {
    static const u8 k[4] = {'D', 'L', 'G', '!'};
    if (!out) return 4;
    if (cap < 4) return 0;
    std::memcpy(out, k, 4);
    return 4;
}
static void x_load(void *, const void *data, u32 size) {
    if (!data) { g_xresets++; return; }
    g_xloads++;
    g_xsaved.assign((const u8 *)data, (const u8 *)data + size);
}
static u32 edid_form(void *, const char *e) { return !strcasecmp(e, "MyGlobal") ? (u32)GLOBV : 0u; }
static bool cond1(Env &e, u16 func, u8 op, f32 value, u32 subj, u32 p1 = 0, u32 p2 = 0, u8 run_on = OSK_COND_RUN_SUBJECT) {
    OskRecCond c{};
    c.func = func;
    c.op = op;
    c.value.f = value;
    c.param1 = p1;
    c.param2 = p2;
    c.run_on = run_on;
    c.param3 = -1;
    OskCondCtx ctx{};
    ctx.quest = QUEST;
    ctx.subject = subj;
    ctx.target = OSK_PLAYER_REF;
    ctx.strict = 1;
    return osk_quest_cond_eval_list(e.qs, &c, 1, &ctx) != 0;
}
// What a running quest reserves other quests do not get, unless their alias may take it: a named thing, a place, one of a
// type (the staff of Arniel's Endeavour went to a hagraven whom Darklight Tower's own quest keeps and puts away)
// T-QUEST26: a quest that completes while one of its objectives is still open no longer steers the player. The
// Golden Claw: the trader's claw is handed in without ever taking the stage that completes "talk to him", so that
// objective stays displayed. It kept its map marker and its line in the HUD, pointing at dialogue that was gone.
static void test_q_completed_open_objective(Env &e) {
    OskQuestSys *qs = e.qs;
    osk_quest_stop(qs, QUEST);
    run(e, 60);
    boss_back(qs);
    CHECK(osk_quest_start(qs, QUEST));
    run(e, 60);
    char hud[128];
    u32 hq = 0;
    OskQuestTarget tg[4];
    CHECK(osk_quest_objective_state(qs, QUEST, 10) == OSK_QOBJ_DISPLAYED);
    CHECK(osk_quest_active_objective(qs, hud, sizeof hud, &hq) && hq == QUEST); /* it steers while it runs */
    CHECK(osk_quest_active_targets(qs, tg, 4) >= 1);
    /* stage 20 completes the quest; its fragment completes objective 10, which the skipped stage would not have done */
    CHECK(osk_quest_set_stage(qs, QUEST, 20));
    run(e, 60);
    CHECK(osk_quest_is_completed(qs, QUEST) && osk_quest_is_running(qs, QUEST)); /* completed, its script runs on */
    osk_q_objective_set(qs, QUEST, 10, OSK_QOBJ_DISPLAYED, 2);
    CHECK(osk_quest_objective_state(qs, QUEST, 10) == (OSK_QOBJ_DISPLAYED | OSK_QOBJ_COMPLETED)); /* a completed quest displays nothing more */
    qs->obj_state[qs->qrows[osk_q_index(qs, QUEST)].objectives.first] = OSK_QOBJ_DISPLAYED; /* (as in a save from before) */
    CHECK(osk_quest_objective_state(qs, QUEST, 10) == OSK_QOBJ_DISPLAYED);       /* open: nothing completed it */
    CHECK(!osk_quest_active_objective(qs, hud, sizeof hud, &hq));                /* no step in the HUD */
    CHECK(osk_quest_active_targets(qs, tg, 4) == 0);                             /* and no marker */
}
// What the HUD tells and what the journal lists, by TESV.exe's rules (0x5521f0 and the natives): an objective completed or
// failed without having been displayed stays hidden, and nothing is told of it.
static void test_objective_rules(Env &e) {
    OskQuestSys *qs = e.qs;
    OskQuestNews n;
    osk_quest_stop(qs, QUEST);
    run(e, 60);
    boss_back(qs);
    while (osk_quest_news(qs, &n)) {}
    CHECK(osk_quest_start(qs, QUEST));
    run(e, 60);
    CHECK(osk_quest_news(qs, &n) && n.kind == OSK_QNEWS_OBJECTIVE && n.quest == QUEST); // (it has no name: no "Started")
    CHECK(!osk_quest_news(qs, &n));
    const auto set = [&](u32 bit, int on) { osk_q_objective_set(qs, QUEST, 10, bit, on); return osk_quest_objective_state(qs, QUEST, 10); };
    CHECK(set(OSK_QOBJ_DISPLAYED, 1) == OSK_QOBJ_DISPLAYED && !osk_quest_news(qs, &n));                          // it is already
    CHECK(set(OSK_QOBJ_DISPLAYED, 2) == OSK_QOBJ_DISPLAYED && osk_quest_news(qs, &n) && n.kind == OSK_QNEWS_OBJECTIVE); // abForce
    CHECK(set(OSK_QOBJ_COMPLETED, 1) == (OSK_QOBJ_DISPLAYED | OSK_QOBJ_COMPLETED));
    CHECK(osk_quest_news(qs, &n) && n.kind == OSK_QNEWS_OBJECTIVE_DONE && n.text[0]);
    CHECK(set(OSK_QOBJ_FAILED, 1) == (OSK_QOBJ_DISPLAYED | OSK_QOBJ_COMPLETED) && !osk_quest_news(qs, &n)); // over is over
    CHECK(set(OSK_QOBJ_DISPLAYED, 2) == OSK_QOBJ_DISPLAYED && osk_quest_news(qs, &n));                    // open again
    CHECK(set(OSK_QOBJ_COMPLETED, 0) == 0);                                                              // dormant
    CHECK(set(OSK_QOBJ_COMPLETED, 1) == OSK_QOBJ_COMPLETED && !osk_quest_news(qs, &n));                  // never displayed: hidden, not told
    CHECK(set(OSK_QOBJ_FAILED, 0) == 0);
    CHECK(set(OSK_QOBJ_FAILED, 1) == OSK_QOBJ_FAILED && !osk_quest_news(qs, &n));
    CHECK(set(OSK_QOBJ_DISPLAYED, 1) == OSK_QOBJ_DISPLAYED && osk_quest_news(qs, &n) && n.kind == OSK_QNEWS_OBJECTIVE);
}
static void test_reserved(Env &e) {
    OskQuestSys *qs = e.qs;
    const u32 q[4] = {Q_WANTS, Q_WANTS_PLACE, Q_WANTS_TYPE, Q_SHARES};
    auto all = [&](int want) { for (u32 i = 0; i < 4; i++) { CHECK(osk_quest_start(qs, q[i]) == (i == 3 || want)); osk_quest_stop(qs, q[i]); } };
    all(1);
    CHECK(osk_quest_start(qs, Q_KEEPS) && osk_quest_alias_ref(qs, Q_KEEPS, 2) == REF_MARKER);
    CHECK(osk_q_reserved(qs, REF_CHEST) && osk_q_reserved(qs, LOC) && osk_q_reserved(qs, REF_MARKER) && !osk_q_reserved(qs, ACHR_BOSS));
    all(0);
    qs->reserves = 0; // the quests a new game begins with take what they name
    all(1);
    qs->reserves = 1;
    osk_quest_stop(qs, Q_KEEPS);
    CHECK(!osk_q_reserved(qs, REF_CHEST));
    all(1);
    // an actor named by his record must live and be there
    osk_quest_stop(qs, QUEST);
    boss_back(qs);
    RefState *r = osk_q_ref(qs, ACHR_BOSS, 1);
    CHECK(r);
    if (!r) return;
    r->flags |= RS_DEAD;
    CHECK(!osk_quest_start(qs, QUEST));
    boss_back(qs);
    r->flags |= RS_DISABLED;
    CHECK(!osk_quest_start(qs, QUEST));
    boss_back(qs);
    CHECK(osk_quest_start(qs, QUEST));
}
static void test_parity(Env &e) {
    OskQuestSys *qs = e.qs;
    // KV: insert, remove (backward shift keeps the other keys reachable), reinsert
    for (u32 i = 1; i <= 8; i++) { u32 *v = osk_q_kv(qs, KV_ANIMVAR, 0x777, i, 1); CHECK(v); if (v) *v = i * 3; }
    for (u32 i = 1; i <= 8; i += 2) osk_q_kv_remove(qs, KV_ANIMVAR, 0x777, i);
    int ok = 1;
    for (u32 i = 1; i <= 8; i++) {
        const u32 *v = osk_q_kv(qs, KV_ANIMVAR, 0x777, i, 0);
        ok &= (i & 1) ? v == nullptr : (v && *v == i * 3);
    }
    CHECK(ok);
    for (u32 i = 2; i <= 8; i += 2) osk_q_kv_remove(qs, KV_ANIMVAR, 0x777, i);
    CHECK(!osk_q_kv(qs, KV_ANIMVAR, 0x777, 2, 0));

    // text tags: alias names, a global by editor id (wf.edid_form), unknown tags kept
    boss_back(qs);
    if (!osk_quest_is_running(qs, QUEST)) CHECK(osk_quest_start(qs, QUEST));
    run(e);
    OskQuestWorldFns wf = {};
    wf.edid_form = edid_form;
    osk_quest_sys_set_world_fns(qs, &wf);
    char out[160], want[160];
    osk_quest_subst_text(qs, QUEST, 0, "<Alias=Boss> of <Alias=Loc>: <Global=MyGlobal> <Foo> <Alias=Nobody>", out, sizeof out);
    std::snprintf(want, sizeof want, "Bandit Chief of Test Dungeon: %d <Foo> <Alias=Nobody>", (int)osk_quest_global(qs, GLOBV));
    CHECK(!std::strcmp(out, want));
    if (std::strcmp(out, want)) std::printf("  subst = '%s'\n", out);
    osk_quest_subst_text(qs, QUEST, 0, "abcdefgh", out, 4); // truncated, terminated
    CHECK(!std::strcmp(out, "abc"));
    osk_quest_sys_set_world_fns(qs, nullptr);

    // conditions with live state
    osk_quest_door_set_open(qs, REF_CHEST, 1);
    CHECK(cond1(e, OSK_CF_GET_OPEN_STATE, OSK_COND_EQ, 1.f, REF_CHEST));
    osk_quest_door_set_open(qs, REF_CHEST, 0);
    CHECK(cond1(e, OSK_CF_GET_OPEN_STATE, OSK_COND_EQ, 3.f, REF_CHEST));
    CHECK(cond1(e, OSK_CF_HAS_KEYWORD, OSK_COND_EQ, 0.f, REF_CHEST, KW)); // a non-actor is answered (no keyword)
    CHECK(cond1(e, OSK_CF_IS_BLEEDING_OUT, OSK_COND_EQ, 0.f, ACHR_BOSS));
    CHECK(cond1(e, OSK_CF_GET_FACTION_RELATION, OSK_COND_LE, 3.f, ACHR_BOSS, OSK_PLAYER_REF));
    // run on combat target: the subject's target answers
    u32 *ct = osk_q_kv(qs, KV_COMBAT, ACHR_BOSS, 0, 1);
    if (ct) *ct = OSK_PLAYER_REF;
    CHECK(cond1(e, OSK_CF_GET_IS_REFERENCE, OSK_COND_EQ, 1.f, ACHR_BOSS, OSK_PLAYER_REF, 0, OSK_COND_RUN_COMBAT_TARGET));
    CHECK(cond1(e, OSK_CF_GET_FACTION_RELATION, OSK_COND_EQ, 1.f, ACHR_BOSS, OSK_PLAYER_REF)); // fighting: enemies
    osk_q_kv_remove(qs, KV_COMBAT, ACHR_BOSS, 0);
    CHECK(cond1(e, OSK_CF_GET_IS_REFERENCE, OSK_COND_EQ, 0.f, ACHR_BOSS, OSK_PLAYER_REF, 0, OSK_COND_RUN_COMBAT_TARGET));
    // bribed
    u32 *sp = osk_q_kv(qs, KV_SPEECH, ACHR_BOSS, 1, 1);
    if (sp) *sp = 1;
    CHECK(cond1(e, OSK_CF_IS_BRIBED_BY_PLAYER, OSK_COND_EQ, 1.f, ACHR_BOSS));
    osk_q_kv_remove(qs, KV_SPEECH, ACHR_BOSS, 1);
    CHECK(cond1(e, OSK_CF_IS_BRIBED_BY_PLAYER, OSK_COND_EQ, 0.f, ACHR_BOSS));

    // the save: version 2 with extension chunks and the extra layer (dialogue); a load forgets the extra layer first
    osk_quest_set_save_extra(qs, x_save, x_load, nullptr);
    std::vector<u8> buf(1 << 20);
    u32 n = osk_quest_save(qs, buf.data(), (u32)buf.size());
    CHECK(n > 0);
    g_xloads = g_xresets = 0;
    CHECK(osk_quest_load(qs, buf.data(), n) == OSK_OK);
    CHECK(g_xresets == 1 && g_xloads == 1 && g_xsaved.size() == 4 && g_xsaved[0] == 'D');
    CHECK(osk_quest_is_running(qs, QUEST));
    osk_quest_set_save_extra(qs, nullptr, nullptr, nullptr);
    run(e);
}

// ---------------------------------------------------------------- Verified bug & Skyrim LE parity tests (Issues 1-9, 15)
struct ParityCbState {
    u32 ground_calls = 0;
    f32 last_z_hint = 0.f;
    f32 ground_ret_z = 0.f;
    u32 motion_calls = 0;
    u32 last_motion_ref = 0;
    s32 last_motion_mode = 0;
    u32 sound_play_calls = 0;
    u32 last_sound_form = 0;
    u32 last_sound_ref = 0;
    s32 sound_stop_inst = 0;
    u32 push_calls = 0;
    u32 push_src = 0, push_actor = 0;
    f32 push_force = 0.f;
    u32 outfit_calls = 0;
    u32 outfit_actor = 0, outfit_form = 0;
    int outfit_sleep = -1;
};

static int parity_ground_cb(void *u, f32 x, f32 y, f32 z_hint, u32 world, u32 cell, f32 *z) {
    (void)x; (void)y; (void)world; (void)cell;
    auto *st = (ParityCbState *)u;
    st->ground_calls++;
    st->last_z_hint = z_hint;
    *z = st->ground_ret_z;
    return 1;
}
static void parity_motion_cb(void *u, u32 ref, s32 mode) {
    auto *st = (ParityCbState *)u;
    st->motion_calls++;
    st->last_motion_ref = ref;
    st->last_motion_mode = mode;
}
static s32 parity_sound_play_cb(void *u, u32 form, u32 ref) {
    auto *st = (ParityCbState *)u;
    st->sound_play_calls++;
    st->last_sound_form = form;
    st->last_sound_ref = ref;
    return 42;
}
static void parity_sound_stop_cb(void *u, s32 inst) {
    auto *st = (ParityCbState *)u;
    st->sound_stop_inst = inst;
}
static void parity_push_cb(void *u, u32 src, u32 actor, f32 force) {
    auto *st = (ParityCbState *)u;
    st->push_calls++;
    st->push_src = src;
    st->push_actor = actor;
    st->push_force = force;
}
static void parity_outfit_cb(void *u, u32 actor, u32 outfit, int sleep) {
    auto *st = (ParityCbState *)u;
    st->outfit_calls++;
    st->outfit_actor = actor;
    st->outfit_form = outfit;
    st->outfit_sleep = sleep;
}

static void test_cart_ai_and_natives_fixes() {
    enum : u32 {
        Q_MQ101 = 0x0003372Bu,
        SC_COND = 0x00089001u,
        G_GATE = 0x00089002u,
        WRLD_T = 0x0000003Cu,
        CELL_E = 0x00089010u,
        NPC_H = 0x00089020u,
        NPC_R = 0x00089021u,
        STAT_C = 0x00089022u,
        REF_CART = 0x00089030u,
        REF_HORSE = 0x00089031u,
        REF_RIDER = 0x00089032u,
        REF_PROP = 0x00089033u,
        REF_CAR1 = 0x00089040u,
        REF_CAR2 = 0x00089041u,
        REF_CAR3 = 0x00089042u,
        ACTI_GATE = 0x00089050u, CELL_GATE = 0x00089051u, REF_GATE = 0x00089052u, REF_GATE_PLAIN = 0x00089053u,
        SND_CART = 0x00089050u,
        OTFT_A = 0x00089051u,
    };

    // Scripts: native bases + TestHarness (invokes GetSitState, SetVehicle, TetherToHorse, SetRestrained,
    // EnableAI, SetMotionType, Sound.Play/StopInstance, PushActorAway, SetOutfit) + CartAndHorseTether/CartDriverScript
    std::vector<Obj> objs;
    objs.push_back(base("Form", "", {}));
    objs.push_back(base("Outfit", "Form", {}));
    objs.push_back(base("Sound", "Form", {
        native_fn("Play", "Int", {{"ObjectReference", "akSource"}}),
        native_fn("StopInstance", "None", {{"Int", "aiPlaybackInstance"}}, true),
    }));
    objs.push_back(base("ObjectReference", "Form", {
        native_fn("TetherToHorse", "None", {{"ObjectReference", "akHorse"}}),
        native_fn("SetMotionType", "None", {{"Int", "aiMotionType"}, {"Bool", "abAllowActivate"}}),
        native_fn("PushActorAway", "None", {{"Actor", "akActorToPush"}, {"Float", "afKnockbackForce"}}),
    }));
    objs.push_back(base("Actor", "ObjectReference", {
        native_fn("SetVehicle", "None", {{"ObjectReference", "akVehicle"}}),
        native_fn("GetSitState", "Int", {}),
        native_fn("SetRestrained", "None", {{"Bool", "abRestrained"}}),
        native_fn("EnableAI", "None", {{"Bool", "abEnable"}}),
        native_fn("SetOutfit", "None", {{"Outfit", "akOutfit"}, {"Bool", "abSleepOutfit"}}),
    }));
    objs.push_back(base("Quest", "Form", {}));

    // Harness script on Q_MQ101 to call Papyrus natives directly and capture return values
    {
        Obj h;
        h.name = "ParityHarness";
        h.parent = "Quest";
        h.vars = {{"Int", "sit_player", N(0)}, {"Int", "sit_npc", N(0)}, {"Int", "snd_handle", N(0)}};
        State st;
        {
            Fn f;
            f.name = "CheckSit";
            f.params = {{"Actor", "p"}, {"Actor", "n"}};
            f.code = {
                call(CALLMETHOD, {I("GetSitState"), I("p"), I("sit_player")}, {}),
                call(CALLMETHOD, {I("GetSitState"), I("n"), I("sit_npc")}, {}),
            };
            st.fns.push_back(f);
        }
        {
            Fn f;
            f.name = "CheckAudioAndActions";
            f.params = {{"Sound", "snd"}, {"ObjectReference", "src"}, {"Actor", "act"}, {"Outfit", "otft"}};
            f.locals = {{"None", "::nv"}};
            f.code = {
                call(CALLMETHOD, {I("Play"), I("snd"), I("snd_handle")}, {I("src")}),
                call(0x19 /* CALLSTATIC */, {I("Sound"), I("StopInstance"), I("::nv")}, {I("snd_handle")}),
                call(CALLMETHOD, {I("PushActorAway"), I("src"), I("::nv")}, {I("act"), F(7.5f)}),
                call(CALLMETHOD, {I("SetOutfit"), I("act"), I("::nv")}, {I("otft"), B(false)}),
                call(CALLMETHOD, {I("SetMotionType"), I("src"), I("::nv")}, {N(1), B(true)}),
            };
            st.fns.push_back(f);
        }
        {
            Fn f;
            f.name = "CheckRestrain";
            f.params = {{"Actor", "act"}, {"Bool", "restrain"}};
            f.locals = {{"None", "::nv"}};
            f.code = {
                call(CALLMETHOD, {I("SetRestrained"), I("act"), I("::nv")}, {I("restrain")}),
            };
            st.fns.push_back(f);
        }
        {
            Fn f;
            f.name = "CheckEnableAI";
            f.params = {{"Actor", "act"}, {"Bool", "en"}};
            f.locals = {{"None", "::nv"}};
            f.code = {
                call(CALLMETHOD, {I("EnableAI"), I("act"), I("::nv")}, {I("en")}),
            };
            st.fns.push_back(f);
        }
        h.states.push_back(st);
        objs.push_back(h);
    }
    // Exterior carriage scripts (Issue 9)
    for (const char *cname : {"CartAndHorseTether", "CartDriverScript"}) {
        Obj co;
        co.name = cname;
        co.parent = "ObjectReference";
        co.vars = {{"Int", "cell_loads", N(0)}};
        State st;
        Fn f;
        f.name = "OnCellLoad";
        f.code = {op(pex::OP_IADD, {I("cell_loads"), I("cell_loads"), N(1)})};
        st.fns.push_back(f);
        co.states.push_back(st);
        objs.push_back(co);
    }

    { // a gate that closes itself on OnLoad: its script is on the ACTI only
        Obj co;
        co.name = "SelfClosingGate";
        co.parent = "ObjectReference";
        co.vars = {{"Int", "loads", N(0)}};
        State st;
        Fn f;
        f.name = "OnLoad";
        f.code = {op(pex::OP_IADD, {I("loads"), I("loads"), N(1)})};
        st.fns.push_back(f);
        co.states.push_back(st);
        objs.push_back(co);
    }

    // Build synthetic ESM with MQ101 quest, a conditional scene on MQ101, cart/horse/rider/prop/carriage refs
    auto mk_vmad_script = [](const char *sname) {
        Bytes vm;
        auto w16 = [&](u16 v) { vm.push_back((u8)v); vm.push_back((u8)(v >> 8)); };
        w16(5); w16(2); w16(1);
        u16 n = (u16)std::strlen(sname);
        w16(n); vm.insert(vm.end(), sname, sname + n);
        vm.push_back(0); w16(0);
        return vm;
    };
    auto mk_ref = [&](const char *t, u32 id, u32 base_id, f32 x, f32 y, f32 z, const char *scr = nullptr) {
        Bytes body = cat({sub("NAME", pod(base_id)), sub("DATA", floats({x, y, z, 0.f, 0.f, 0.f}))});
        if (scr) body = cat({body, sub("VMAD", mk_vmad_script(scr))});
        return record(t, 0x400u /* persistent */, id, body);
    };

    Bytes g_glob = group(label_tag("GLOB"), 0,
                         record("GLOB", 0, G_GATE, cat({sub("EDID", zs("GateGlob")), sub("FNAM", pod((u8)'f')), sub("FLTV", pod(0.f))})));
    Bytes g_stat = group(label_tag("STAT"), 0, record("STAT", 0, STAT_C, sub("EDID", zs("CartStat"))));
    auto npc_r = [&](u32 id, const char *edid) {
        Bytes acbs(24, 0), aidt(20, 0);
        return record("NPC_", 0, id, cat({sub("EDID", zs(edid)), sub("ACBS", acbs), sub("AIDT", aidt), sub("FULL", zs(edid))}));
    };
    Bytes g_npc = group(label_tag("NPC_"), 0, cat({npc_r(NPC_H, "CartHorse"), npc_r(NPC_R, "CartRider")}));

    Bytes qdnam(12, 0);
    qdnam[0] = 0x01; qdnam[4] = 80;
    Bytes g_qust = group(label_tag("QUST"), 0,
                         record("QUST", 0, Q_MQ101, cat({sub("EDID", zs("MQ101")), sub("VMAD", mk_vmad_script("ParityHarness")), sub("DNAM", qdnam)})));

    // Scene SC_COND on Q_MQ101 with a scene-level CTDA condition: GetGlobalValue(G_GATE) == 1.0
    Bytes g_scen;
    {
        Bytes ctda(32, 0);
        ctda[0] = 0x00; // ==
        f32 one = 1.f;
        std::memcpy(&ctda[4], &one, 4);
        u16 fn = (u16)OSK_CF_GET_GLOBAL_VALUE;
        std::memcpy(&ctda[8], &fn, 2);
        u32 p1 = G_GATE;
        std::memcpy(&ctda[12], &p1, 4);
        g_scen = group(label_tag("SCEN"), 0, record("SCEN", 0, SC_COND, cat({
            sub("EDID", zs("MQ101CondScene")),
            sub("FNAM", pod((u32)0)),
            sub("PNAM", pod((u32)Q_MQ101)),
            sub("CTDA", ctda),
            sub("HNAM", {}),
            sub("NAM0", zs("Phase0")),
            sub("HNAM", {}),
        })));
    }

    Bytes pcell = record("CELL", 0, CELL_E, cat({sub("EDID", zs("ExtPersist")), sub("DATA", pod((u16)0))}));
    Bytes cell_children = cat({
        mk_ref("REFR", REF_CART, STAT_C, 100.f, 100.f, 100.f),
        mk_ref("ACHR", REF_HORSE, NPC_H, 100.f, 300.f, 100.f),
        mk_ref("ACHR", REF_RIDER, NPC_R, 100.f, 100.f, 100.f),
        mk_ref("REFR", REF_PROP, STAT_C, 200.f, 200.f, 100.f),
        // 3 exterior carriage refs in cell (0,0) to verify time-sliced OnCellLoad budget (max 2 per frame!)
        mk_ref("REFR", REF_CAR1, STAT_C, 500.f, 500.f, 100.f, "CartAndHorseTether"),
        mk_ref("REFR", REF_CAR2, STAT_C, 600.f, 500.f, 100.f, "CartDriverScript"),
        mk_ref("REFR", REF_CAR3, STAT_C, 700.f, 500.f, 100.f, "CartAndHorseTether"),
    });
    Bytes pchildren = group(CELL_E, esm::GRP_CELL_CHILDREN, group(CELL_E, esm::GRP_CELL_PERSISTENT, cell_children));
    Bytes wrld = record("WRLD", 0, WRLD_T, sub("EDID", zs("Tamriel")));
    Bytes g_wrld = group(label_tag("WRLD"), 0, cat({wrld, group(WRLD_T, esm::GRP_WORLD_CHILDREN, cat({pcell, pchildren}))}));
    Bytes g_acti = group(label_tag("ACTI"), 0, record("ACTI", 0, ACTI_GATE, cat({sub("EDID", zs("Gate")), sub("VMAD", mk_vmad_script("SelfClosingGate"))})));
    Bytes gates = cat({mk_ref("REFR", REF_GATE, ACTI_GATE, 0.f, 0.f, 0.f), mk_ref("REFR", REF_GATE_PLAIN, STAT_C, 50.f, 0.f, 0.f)});
    Bytes g_cell = group(label_tag("CELL"), 0, cat({record("CELL", 0, CELL_GATE, cat({sub("EDID", zs("Dungeon")), sub("DATA", pod((u16)1))})),
                                                    group(CELL_GATE, esm::GRP_CELL_CHILDREN, group(CELL_GATE, esm::GRP_CELL_PERSISTENT, gates))}));
    Bytes plugin = cat({tes4(esm::REC_MASTER, {}), g_glob, g_stat, g_acti, g_npc, g_qust, g_scen, g_cell, g_wrld});

    esm::LoadOrder lo;
    std::string err;
    CHECK(lo.add_bytes("parity.esm", std::move(plugin), &err) && lo.build(&err));
    rec::Result rr;
    rec::Options ro;
    CHECK(rec::convert_records(lo, nullptr, ro, rr, &err));
    ai::Result ar;
    CHECK(ai::convert_ai(lo, ar, &err));

    script::Compiler comp;
    for (auto &o : objs) {
        pexb::Writer w;
        auto bytes = w.build(o);
        auto f = std::make_unique<pex::File>();
        CHECK(pex::parse(bytes.data(), bytes.size(), *f, &err));
        comp.add(std::move(f));
    }
    CHECK(comp.compile(&err));
    script::VmadStats vs;
    std::vector<u8> bind = script::build_bindings(lo, comp, vs);
    std::map<u32, const script::ClassInfo *> by_id;
    for (auto *c : comp.classes()) by_id[c->name_id] = c;
    auto index = comp.index_payload();

    std::vector<u8> vm_mem(2u << 20);
    OskQuestVmUser vmu{nullptr};
    OskScriptConfig scfg{};
    scfg.mem = vm_mem.data(); scfg.mem_size = vm_mem.size();
    scfg.max_instances = 64; scfg.max_stacks = 16; scfg.max_strings = 256; scfg.max_arrays = 16;
    scfg.load_class = [](void *u, u32 cid, u64, u32 *sz) -> const void * {
        auto *m = (std::map<u32, const script::ClassInfo *> *)u;
        auto it = m->find(cid);
        if (it == m->end()) return nullptr;
        *sz = (u32)it->second->payload.size();
        return it->second->payload.data();
    };
    scfg.loader_user = &by_id;
    scfg.form_is_a = osk_quest_vm_form_is_a;
    scfg.attach_on_demand = osk_quest_vm_attach_on_demand;
    scfg.host_user = &vmu;
    OskScriptVM *vm = osk_script_vm_create(&scfg, index.data(), (u32)index.size());
    CHECK(vm != nullptr);

    auto find_tab = [&](const std::vector<world::Payload> &pl, const char *tag4) -> const void * {
        u64 k = rec::table_key(OSK_FOURCC(tag4[0], tag4[1], tag4[2], tag4[3]));
        for (const auto &p : pl) if (p.key == k) return p.bytes.data();
        return nullptr;
    };
    OskQuestConfig qc{};
    osk_quest_default_config(&qc);
    qc.vm = vm;
    qc.bindings = bind.data();
    qc.instant_scenes = 0;
    qc.tables.qust = find_tab(rr.payloads, "QUST");
    qc.tables.glob = find_tab(rr.payloads, "GLOB");
    qc.tables.refl = find_tab(rr.payloads, "REFL");
    qc.tables.npc  = find_tab(rr.payloads, "NPC_");
    qc.tables.strp = find_tab(rr.payloads, "STRP");
    qc.tables.cndp = find_tab(rr.payloads, "CNDP");
    qc.tables.scen = find_tab(rr.payloads, "SCEN");
    qc.tables.strd = find_tab(rr.payloads, "STRD");
    qc.tables.pkai = find_tab(ar.payloads, "PKAI");
    qc.tables.trig = find_tab(ar.payloads, "TRIG");
    std::vector<u8> qmem(osk_quest_sys_mem_size(&qc));
    qc.mem = qmem.data(); qc.mem_size = qmem.size();
    OskQuestSys *qs = osk_quest_sys_create(&qc);
    CHECK(qs != nullptr);
    vmu.sys = qs;

    ParityCbState cb{};
    OskQuestWorldFns wf{};
    wf.user = &cb;
    wf.ground = parity_ground_cb;
    wf.set_motion_type = parity_motion_cb;
    wf.sound_play = parity_sound_play_cb;
    wf.sound_stop = parity_sound_stop_cb;
    wf.push_actor_away = parity_push_cb;
    wf.set_outfit = parity_outfit_cb;
    osk_quest_sys_set_world_fns(qs, &wf);

    // Put player far away first so exterior carriage pass doesn't fire prematurely
    f32 far_p[3] = {40000.f, 40000.f, 100.f};
    osk_quest_sys_set_player(qs, far_p, WRLD_T, 0);
    CHECK(osk_quest_start(qs, Q_MQ101));
    osk_quest_sys_update(qs, 0.05f, 0);

    OskScriptInst h_inst = osk_script_instance_find(vm, Q_MQ101, 0, osk_script_name(vm, "ParityHarness"));
    CHECK(h_inst != 0);

    // Issue 15: MQ101 scene conditions are evaluated (not bypassed)
    CHECK(osk_quest_scene_start(qs, SC_COND) == 0);
    CHECK(!osk_quest_scene_playing(qs, SC_COND));
    osk_quest_set_global(qs, G_GATE, 1.f);
    CHECK(osk_quest_scene_start(qs, SC_COND) == 1);
    CHECK(osk_quest_scene_playing(qs, SC_COND));
    osk_quest_scene_stop(qs, SC_COND);

    // Issue 4: TetherToHorse + TetherToHorse(0) must NOT untether existing cart!
    osk_q_tether(qs, REF_CART, REF_HORSE);
    CHECK(qs->ntethers == 1);
    osk_q_tether(qs, REF_CART, 0); // TESV.exe 0x00908060: logs warning, keeps tether intact
    CHECK(qs->ntethers == 1 && qs->tethers[0].horse == REF_HORSE);

    // Issue 2: Cart wheel ground check passes ref_z + 32 (not +128) and rejects overhead hits beyond CART_PROBE_TOL (96)
    cb.ground_calls = 0;
    cb.ground_ret_z = 220.f; // +120 u overhead arch -> MUST be rejected (> 96 u tol)
    osk_quest_sys_update(qs, 0.033f, 0);
    CHECK(cb.ground_calls > 0);
    CHECK(std::fabs(cb.last_z_hint - 132.f) < 1.f); // 100 + 32 = 132 (NOT 228!)
    CHECK(std::fabs(qs->tethers[0].pos[2] - 100.f) < 1.f); // did not snap up to 220 overhead arch!
    cb.ground_ret_z = 140.f; // +40 u slope -> accepted (< 96 u tol)
    for (int i = 0; i < 30; i++) osk_quest_sys_update(qs, 0.033f, 0);
    CHECK(qs->tethers[0].pos[2] > 125.f && qs->tethers[0].pos[2] <= 141.f);

    // Issue 5: Cart yaw spring clamp zeros rv[2] when clamped (no velocity windup)
    qs->tethers[0].rv[2] = 50.f; // inject huge angular velocity
    osk_quest_sys_update(qs, 0.033f, 0);
    CHECK(std::fabs(qs->tethers[0].rv[2]) < 1e-4f);

    // Issue 3 + Issue 1 + Issue 4: SetVehicle, Actor.GetSitState, ExitCartEnd, SetVehicle(self)
    osk_q_set_vehicle(qs, OSK_PLAYER_REF, REF_CART);
    osk_q_set_vehicle(qs, REF_RIDER, REF_CART);
    {
        OskScriptValue args[2] = {osk_script_obj(OSK_PLAYER_REF, 0), osk_script_obj(REF_RIDER, 0)};
        osk_script_call(vm, h_inst, osk_script_name(vm, "CheckSit"), args, 2);
        osk_quest_sys_update(qs, 0.01f, 0);
        OskScriptValue vp{}, vn{};
        CHECK(osk_script_instance_get_var(vm, h_inst, osk_script_name(vm, "sit_player"), &vp) == OSK_OK && vp.v.i == 3);
        CHECK(osk_script_instance_get_var(vm, h_inst, osk_script_name(vm, "sit_npc"), &vn) == OSK_OK && vn.v.i == 3);
    }
    // Issue 1: osk_quest_anim_event("ExitCartEnd") detaches rider
    osk_quest_anim_event(qs, REF_RIDER, "ExitCartEnd");
    f32 seat[3];
    CHECK(!osk_quest_rider_seat(qs, REF_RIDER, seat, nullptr));
    // Issue 4: SetVehicle(self) detaches player just like SetVehicle(0)
    osk_q_set_vehicle(qs, OSK_PLAYER_REF, OSK_PLAYER_REF);
    CHECK(!osk_quest_player_vehicle(qs, seat));
    {
        OskScriptValue args[2] = {osk_script_obj(OSK_PLAYER_REF, 0), osk_script_obj(REF_RIDER, 0)};
        osk_script_call(vm, h_inst, osk_script_name(vm, "CheckSit"), args, 2);
        osk_quest_sys_update(qs, 0.01f, 0);
        OskScriptValue vp{}, vn{};
        CHECK(osk_script_instance_get_var(vm, h_inst, osk_script_name(vm, "sit_player"), &vp) == OSK_OK && vp.v.i == 0);
        CHECK(osk_script_instance_get_var(vm, h_inst, osk_script_name(vm, "sit_npc"), &vn) == OSK_OK && vn.v.i == 0);
    }

    // Issue 6: SetRestrained(true) & EnableAI(false) halt actor via HOLD directive + ignore combat
    {
        OskScriptValue args[2] = {osk_script_obj(REF_RIDER, 0), osk_script_bool(1)};
        osk_script_call(vm, h_inst, osk_script_name(vm, "CheckRestrain"), args, 2);
        osk_quest_sys_update(qs, 0.01f, 0);
        CHECK(osk_quest_actor_restrained(qs, REF_RIDER) == 1);
        CHECK(osk_quest_ignores_combat(qs, REF_RIDER) == 1);
        OskQuestAiDirective dir{};
        CHECK(osk_quest_ai_directive(qs, REF_RIDER, &dir) == 1);
        CHECK(dir.kind == OSK_QAI_DIR_HOLD && dir.walking == 0 && dir.ignores == 1);
        // Unrestrain
        args[1] = osk_script_bool(0);
        osk_script_call(vm, h_inst, osk_script_name(vm, "CheckRestrain"), args, 2);
        osk_quest_sys_update(qs, 0.01f, 0);
        CHECK(osk_quest_actor_restrained(qs, REF_RIDER) == 0);
        // EnableAI(false) -> restrained; EnableAI(true) -> cleared
        args[1] = osk_script_bool(0);
        osk_script_call(vm, h_inst, osk_script_name(vm, "CheckEnableAI"), args, 2);
        osk_quest_sys_update(qs, 0.01f, 0);
        CHECK(osk_quest_actor_restrained(qs, REF_RIDER) == 1);
        args[1] = osk_script_bool(1);
        osk_script_call(vm, h_inst, osk_script_name(vm, "CheckEnableAI"), args, 2);
        osk_quest_sys_update(qs, 0.01f, 0);
        CHECK(osk_quest_actor_restrained(qs, REF_RIDER) == 0);
    }

    // Issue 7 & Issue 8: SetMotionType on non-cart prop, Sound.Play -> StopInstance, PushActorAway, SetOutfit
    {
        OskScriptValue args[4] = {osk_script_obj(SND_CART, 0), osk_script_obj(REF_PROP, 0),
                                  osk_script_obj(REF_RIDER, 0), osk_script_obj(OTFT_A, 0)};
        osk_script_call(vm, h_inst, osk_script_name(vm, "CheckAudioAndActions"), args, 4);
        osk_quest_sys_update(qs, 0.01f, 0);
        OskScriptValue sh{};
        CHECK(osk_script_instance_get_var(vm, h_inst, osk_script_name(vm, "snd_handle"), &sh) == OSK_OK && sh.v.i == 42);
        CHECK(cb.sound_play_calls == 1 && cb.last_sound_form == SND_CART && cb.last_sound_ref == REF_PROP);
        CHECK(cb.sound_stop_inst == 42);
        CHECK(cb.push_calls == 1 && cb.push_src == REF_PROP && cb.push_actor == REF_RIDER && std::fabs(cb.push_force - 7.5f) < 1e-3f);
        CHECK(cb.outfit_calls == 1 && cb.outfit_actor == REF_RIDER && cb.outfit_form == OTFT_A && cb.outfit_sleep == 0);
        CHECK(osk_quest_actor_outfit(qs, REF_RIDER, 0) == OTFT_A);
        CHECK(cb.motion_calls == 1 && cb.last_motion_ref == REF_PROP && cb.last_motion_mode == 1);
        // Tethered cart SetMotionType freezes the cart and does NOT forward to non-cart callback
        osk_q_set_motion_type(qs, REF_CART, 4);
        CHECK(qs->tethers[0].frozen == 1 && cb.motion_calls == 1);
    }

    // Issue 9: Time-sliced exterior OnCellLoad for Hold carriages (no OSK_EXT_CELL_PASS=1 required, <= 2/frame)
    {
        f32 near_p[3] = {500.f, 500.f, 100.f};
        osk_quest_sys_set_player(qs, near_p, WRLD_T, 0);
        // Frame 1: at most 2 of the 3 carriage scripts fire OnCellLoad
        osk_quest_sys_update(qs, 0.033f, 0);
        auto car_loads = [&](u32 ref, const char *cls) -> s32 {
            OskScriptInst ins = osk_script_instance_find(vm, ref, 0, osk_script_name(vm, cls));
            if (!ins) return 0;
            OskScriptValue v{};
            return osk_script_instance_get_var(vm, ins, osk_script_name(vm, "cell_loads"), &v) == OSK_OK ? v.v.i : 0;
        };
        s32 c1 = car_loads(REF_CAR1, "CartAndHorseTether");
        s32 c2 = car_loads(REF_CAR2, "CartDriverScript");
        s32 c3 = car_loads(REF_CAR3, "CartAndHorseTether");
        CHECK(c1 + c2 + c3 == 2); // strictly time-sliced to 2 scripts/frame!
        // Frame 2: the 3rd carriage script fires
        osk_quest_sys_update(qs, 0.033f, 0);
        c1 = car_loads(REF_CAR1, "CartAndHorseTether");
        c2 = car_loads(REF_CAR2, "CartDriverScript");
        c3 = car_loads(REF_CAR3, "CartAndHorseTether");
        CHECK(c1 == 1 && c2 == 1 && c3 == 1);
    }
    // The player walks into an interior: a gate with scripts on its base form only gets its OnLoad, once
    {
        f32 in[3] = {0.f, 0.f, 0.f};
        auto loads = [&] {
            OskScriptInst ins = osk_script_instance_find(vm, REF_GATE, 0, osk_script_name(vm, "SelfClosingGate"));
            OskScriptValue v{};
            return ins && osk_script_instance_get_var(vm, ins, osk_script_name(vm, "loads"), &v) == OSK_OK ? v.v.i : 0;
        };
        CHECK(loads() == 0);
        osk_quest_sys_set_player(qs, in, 0, CELL_GATE);
        for (int i = 0; i < 4; i++) osk_quest_sys_update(qs, 0.033f, 0);
        CHECK(loads() == 1);
        CHECK(!osk_q_ref(qs, REF_GATE_PLAIN, 0)); // nothing scripted: no state for it
    }

    osk_quest_sys_destroy(qs);
    osk_script_vm_destroy(vm);
}

// Ghidra audit regressions for quest engine, natives, conditions, scenes & cart AI (Items 1-7).
static void test_ghidra_audit_quest_fixes() {
    using namespace pexb;
    enum : u8 { IADD = 0x01, ASSIGN = 0x0D, CAST = 0x0E, CALLSTATIC = 0x19 };
    auto mk_vmad_script = [](const char *sname) {
        Bytes vm;
        auto w16 = [&](u16 v) { vm.push_back((u8)v); vm.push_back((u8)(v >> 8)); };
        w16(5); w16(2); w16(1);
        u16 n = (u16)std::strlen(sname);
        w16(n); vm.insert(vm.end(), sname, sname + n);
        vm.push_back(0); w16(0);
        return sub("VMAD", vm);
    };
    const u32 WRLD_T   = 0x0000003Cu;
    const u32 CELL_E   = 0x00000D74u;
    const u32 LOC_A    = 0x00090001u;
    const u32 LOC_B    = 0x00090002u;
    const u32 SPEL_ST  = 0x00090010u; // Player starting spell & NPC base spell
    const u32 WEAP_SW  = 0x00090020u; // Weapon form
    const u32 FACT_A   = 0x00090030u; // Base NPC faction
    const u32 FACT_B   = 0x00090031u; // Dynamically added faction
    const u32 ITEM_A   = 0x00090040u;
    const u32 ITEM_B   = 0x00090041u;
    const u32 STAT_BOX = 0x00090050u;
    const u32 STAT_DYN = 0x00090051u; // Only placed dynamically via PlaceAtMe (not in REFL)
    const u32 NPC_PLR  = 0x00000007u; // Player base NPC_
    const u32 NPC_A    = 0x00090060u;
    const u32 NPC_B    = 0x00090061u;
    const u32 REF_CYC1 = 0x00090101u; // Cyclic enable-parent chain A <-> B
    const u32 REF_CYC2 = 0x00090102u;
    const u32 REF_LOCK = 0x00090103u; // XLOC-locked ref (no runtime override)
    const u32 REF_NPC1 = 0x00090104u; // Actor in LOC_A
    const u32 REF_NPC2 = 0x00090105u; // Actor in LOC_B
    const u32 REF_CART = 0x00090106u;
    const u32 REF_HORS = 0x00090107u;
    const u32 Q_HOST   = 0x00090200u; // Harness quest
    const u32 Q_FAIL   = 0x00090201u; // Quest with impossible required alias (for deferred Quest.Start abort)
    const u32 Q_EXT    = 0x00090202u; // External quest with alias 0
    const u32 Q_LIVE   = 0x00090203u; // Quest with OSK_QFILL_EXTERNAL & OSK_QFILL_LOC_OF_ALIAS
    const u32 Q_ALFI   = 0x00090204u; // Quest with ALFI (alias 0 forces into alias 1)
    const u32 Q_NAMED  = 0x00090205u; // Quest whose named reference fails its alias' conditions (required: no start)
    const u32 Q_NAMED2 = 0x00090206u; // The same alias optional, and one whose conditions its named reference meets
    const u32 Q_NEAR   = 0x00090207u; // Quest that looks for NpcB "in the loaded area"
    const u32 SC_TEST  = 0x00090300u; // Scene for Scene.Stop AI notification
    const u32 PK_SCEN  = 0x00090400u; // Scene package (Hold Position)

    std::vector<Obj> objs;
    {
        Obj o; o.name = "Form"; State s;
        s.fns.push_back(native_fn("GetFormID", "Int", {}, false));
        o.states.push_back(s); objs.push_back(o);
    }
    {
        Obj o; o.name = "ObjectReference"; o.parent = "Form"; State s;
        s.fns.push_back(native_fn("IsLocked", "Bool", {}, false));
        s.fns.push_back(native_fn("Lock", "None", {{"Bool", "abLock"}}, false));
        s.fns.push_back(native_fn("PlaceAtMe", "ObjectReference", {{"Form", "akFormToPlace"}}, false));
        s.fns.push_back(native_fn("Reset", "None", {{"ObjectReference", "akTarget"}}, false));
        s.fns.push_back(native_fn("AddInventoryEventFilter", "None", {{"Form", "akFilter"}}, false));
        s.fns.push_back(native_fn("RemoveAllInventoryEventFilters", "None", {}, false));
        {
            Fn f; f.name = "OnItemAdded";
            f.params = {{"Form", "b"}, {"Int", "c"}, {"ObjectReference", "r"}, {"ObjectReference", "src"}};
            s.fns.push_back(f);
        }
        o.states.push_back(s); objs.push_back(o);
    }
    {
        Obj o; o.name = "Actor"; o.parent = "ObjectReference"; State s;
        s.fns.push_back(native_fn("RemoveSpell", "Bool", {{"Form", "akSpell"}}, false));
        s.fns.push_back(native_fn("HasSpell", "Bool", {{"Form", "akSpell"}}, false));
        s.fns.push_back(native_fn("DamageActorValue", "None", {{"String", "av"}, {"Float", "v"}}, false));
        s.fns.push_back(native_fn("GetActorValue", "Float", {{"String", "av"}}, false));
        s.fns.push_back(native_fn("GetBaseActorValue", "Float", {{"String", "av"}}, false));
        s.fns.push_back(native_fn("ResetHealthAndLimbs", "None", {}, false));
        s.fns.push_back(native_fn("Kill", "None", {{"Actor", "akKiller"}}, false));
        s.fns.push_back(native_fn("Resurrect", "None", {}, false));
        s.fns.push_back(native_fn("IsDead", "Bool", {}, false));
        s.fns.push_back(native_fn("AddToFaction", "None", {{"Form", "f"}}, false));
        s.fns.push_back(native_fn("IsInFaction", "Bool", {{"Form", "f"}}, false));
        s.fns.push_back(native_fn("RemoveFromAllFactions", "None", {}, false));
        s.fns.push_back(native_fn("GetEquippedWeapon", "Form", {{"Bool", "abLeftHand"}}, false));
        o.states.push_back(s); objs.push_back(o);
    }
    {
        Obj o; o.name = "Location"; o.parent = "Form"; State s;
        s.fns.push_back(native_fn("SetCleared", "None", {{"Bool", "abCleared"}}, false));
        s.fns.push_back(native_fn("IsCleared", "Bool", {}, false));
        o.states.push_back(s); objs.push_back(o);
    }
    {
        Obj o; o.name = "Quest"; o.parent = "Form"; State s;
        s.fns.push_back(native_fn("Start", "Bool", {}, false));
        o.states.push_back(s); objs.push_back(o);
    }
    {
        Obj o; o.name = "Utility"; State s;
        s.fns.push_back(native_fn("WaitGameTime", "None", {{"Float", "afHours"}}, true));
        o.states.push_back(s); objs.push_back(o);
    }
    {
        Obj o; o.name = "Game"; State s;
        s.fns.push_back(native_fn("GetPlayer", "Actor", {}, true));
        s.fns.push_back(native_fn("FindClosestReferenceOfType", "ObjectReference",
                                  {{"Form", "b"}, {"Float", "x"}, {"Float", "y"}, {"Float", "z"}, {"Float", "r"}}, true));
        o.states.push_back(s); objs.push_back(o);
    }
    {
        Obj o; o.name = "AuditHarness"; o.parent = "Quest";
        o.vars = {{"Int", "start_res", N(-1)}, {"Int", "loc_clr1", N(-1)}, {"Int", "loc_clr2", N(-1)},
                  {"Int", "locked1", N(-1)}, {"Int", "locked2", N(-1)},
                  {"Int", "has_sp1", N(-1)}, {"Int", "has_sp2", N(-1)}, {"Int", "rem_sp", N(-1)},
                  {"Int", "wait_done", N(0)}, {"Int", "in_fac1", N(-1)}, {"Int", "in_fac2", N(-1)},
                  {"Int", "eq_weap", N(0)}, {"Int", "found_ref", N(0)}, {"Int", "items_heard", N(0)}};
        State s;
        {
            Fn f; f.name = "StartFailQuest"; f.params = {{"Quest", "q"}}; f.locals = {{"Bool", "r"}};
            f.code = {call(CALLMETHOD, {I("Start"), I("q"), I("r")}, {}),
                      op(CAST, {I("start_res"), I("r")})};
            s.fns.push_back(f);
        }
        {
            Fn f; f.name = "TestLocClear"; f.params = {{"Location", "loc"}}; f.locals = {{"None", "::n"}, {"Bool", "b"}};
            f.code = {call(CALLMETHOD, {I("SetCleared"), I("loc"), I("::n")}, {B(true)}),
                      call(CALLMETHOD, {I("IsCleared"), I("loc"), I("b")}, {}),
                      op(CAST, {I("loc_clr1"), I("b")}),
                      call(CALLMETHOD, {I("SetCleared"), I("loc"), I("::n")}, {B(false)}),
                      call(CALLMETHOD, {I("IsCleared"), I("loc"), I("b")}, {}),
                      op(CAST, {I("loc_clr2"), I("b")})};
            s.fns.push_back(f);
        }
        {
            Fn f; f.name = "TestLock"; f.params = {{"ObjectReference", "r"}}; f.locals = {{"None", "::n"}, {"Bool", "b"}};
            f.code = {call(CALLMETHOD, {I("IsLocked"), I("r"), I("b")}, {}),
                      op(CAST, {I("locked1"), I("b")}),
                      call(CALLMETHOD, {I("Lock"), I("r"), I("::n")}, {B(false)}),
                      call(CALLMETHOD, {I("IsLocked"), I("r"), I("b")}, {}),
                      op(CAST, {I("locked2"), I("b")})};
            s.fns.push_back(f);
        }
        {
            Fn f; f.name = "TestSpell"; f.params = {{"Actor", "a"}, {"Form", "sp"}}; f.locals = {{"Bool", "b"}};
            f.code = {call(CALLMETHOD, {I("HasSpell"), I("a"), I("b")}, {I("sp")}),
                      op(CAST, {I("has_sp1"), I("b")}),
                      call(CALLMETHOD, {I("RemoveSpell"), I("a"), I("b")}, {I("sp")}),
                      op(CAST, {I("rem_sp"), I("b")}),
                      call(CALLMETHOD, {I("HasSpell"), I("a"), I("b")}, {I("sp")}),
                      op(CAST, {I("has_sp2"), I("b")})};
            s.fns.push_back(f);
        }
        {
            Fn f; f.name = "TestWaitGame"; f.locals = {{"None", "::n"}};
            f.code = {call(CALLSTATIC, {I("Utility"), I("WaitGameTime"), I("::n")}, {F(2.f)}),
                      op(ASSIGN, {I("wait_done"), N(1)})};
            s.fns.push_back(f);
        }
        {
            Fn f; f.name = "TestHealAndRes"; f.params = {{"Actor", "a"}}; f.locals = {{"None", "::n"}};
            f.code = {call(CALLMETHOD, {I("DamageActorValue"), I("a"), I("::n")}, {S("Health"), F(60.f)}),
                      call(CALLMETHOD, {I("ResetHealthAndLimbs"), I("a"), I("::n")}, {})};
            s.fns.push_back(f);
        }
        {
            Fn f; f.name = "TestKillAndRes"; f.params = {{"Actor", "a"}}; f.locals = {{"None", "::n"}};
            f.code = {call(CALLMETHOD, {I("DamageActorValue"), I("a"), I("::n")}, {S("Health"), F(80.f)}),
                      call(CALLMETHOD, {I("Kill"), I("a"), I("::n")}, {I("a")}),
                      call(CALLMETHOD, {I("Resurrect"), I("a"), I("::n")}, {})};
            s.fns.push_back(f);
        }
        {
            Fn f; f.name = "TestReset"; f.params = {{"Actor", "a"}, {"ObjectReference", "to"}}; f.locals = {{"None", "::n"}};
            f.code = {call(CALLMETHOD, {I("Reset"), I("a"), I("::n")}, {I("to")})};
            s.fns.push_back(f);
        }
        {
            Fn f; f.name = "TestFactions"; f.params = {{"Actor", "a"}, {"Form", "fb"}}; f.locals = {{"None", "::n"}, {"Bool", "b"}};
            f.code = {call(CALLMETHOD, {I("AddToFaction"), I("a"), I("::n")}, {I("fb")}),
                      call(CALLMETHOD, {I("IsInFaction"), I("a"), I("b")}, {I("fb")}),
                      op(CAST, {I("in_fac1"), I("b")}),
                      call(CALLMETHOD, {I("RemoveFromAllFactions"), I("a"), I("::n")}, {}),
                      call(CALLMETHOD, {I("IsInFaction"), I("a"), I("b")}, {I("fb")}),
                      op(CAST, {I("in_fac2"), I("b")})};
            s.fns.push_back(f);
        }
        {
            Fn f; f.name = "TestEqWeap"; f.locals = {{"Actor", "p"}, {"Form", "w"}};
            f.code = {call(CALLSTATIC, {I("Game"), I("GetPlayer"), I("p")}, {}),
                      call(CALLMETHOD, {I("GetEquippedWeapon"), I("p"), I("w")}, {B(false)}),
                      call(CALLMETHOD, {I("GetFormID"), I("w"), I("eq_weap")}, {})};
            s.fns.push_back(f);
        }
        {
            Fn f; f.name = "TestPlaceAndFind"; f.params = {{"Form", "base"}};
            f.locals = {{"Actor", "p"}, {"ObjectReference", "r"}, {"ObjectReference", "f"}};
            f.code = {call(CALLSTATIC, {I("Game"), I("GetPlayer"), I("p")}, {}),
                      call(CALLMETHOD, {I("PlaceAtMe"), I("p"), I("r")}, {I("base")}),
                      call(CALLSTATIC, {I("Game"), I("FindClosestReferenceOfType"), I("f")},
                           {I("base"), F(0.f), F(0.f), F(0.f), F(500.f)}),
                      call(CALLMETHOD, {I("GetFormID"), I("f"), I("found_ref")}, {})};
            s.fns.push_back(f);
        }
        o.states.push_back(s); objs.push_back(o);
    }
    {
        Obj o; o.name = "FilterPlayer"; o.parent = "Actor";
        o.vars = {{"Int", "heard", N(0)}};
        State s;
        for (const char *off : {"OnUnequipped", "OnObjectUnequipped"}) {
            Fn f; f.name = off;
            f.params = {{"Form", "a"}, {"ObjectReference", "r"}};
            if (!std::strcmp(off, "OnUnequipped")) f.params.pop_back();
            f.code = {op(IADD, {I("heard"), I("heard"), N(100)})};
            s.fns.push_back(f);
        }
        {
            Fn f; f.name = "SetupFilters"; f.params = {{"Form", "ia"}, {"Form", "ib"}}; f.locals = {{"None", "::n"}};
            f.code = {call(CALLMETHOD, {I("AddInventoryEventFilter"), I("self"), I("::n")}, {I("ia")}),
                      call(CALLMETHOD, {I("RemoveAllInventoryEventFilters"), I("self"), I("::n")}, {}),
                      call(CALLMETHOD, {I("AddInventoryEventFilter"), I("self"), I("::n")}, {I("ib")})};
            s.fns.push_back(f);
        }
        {
            Fn f; f.name = "OnItemAdded";
            f.params = {{"Form", "b"}, {"Int", "c"}, {"ObjectReference", "r"}, {"ObjectReference", "src"}};
            f.code = {op(IADD, {I("heard"), I("heard"), N(1)})};
            s.fns.push_back(f);
        }
        o.states.push_back(s); objs.push_back(o);
    }

    auto mk_xesp = [](u32 parent, u8 flags) -> Bytes {
        Bytes b(8, 0);
        std::memcpy(&b[0], &parent, 4);
        b[4] = flags;
        return sub("XESP", b);
    };
    auto mk_acbs = [](u32 flags, u16 level) -> Bytes {
        Bytes b(24, 0);
        std::memcpy(&b[0], &flags, 4);
        std::memcpy(&b[8], &level, 2);
        return sub("ACBS", b);
    };
    auto mk_dnam = [](u16 hp, u16 mp, u16 sp) -> Bytes {
        Bytes b(52, 0);
        std::memcpy(&b[36], &hp, 2);
        std::memcpy(&b[38], &mp, 2);
        std::memcpy(&b[40], &sp, 2);
        return sub("DNAM", b);
    };
    auto mk_snam = [](u32 fac, s8 rank) -> Bytes {
        Bytes b(8, 0);
        std::memcpy(&b[0], &fac, 4);
        b[4] = (u8)rank;
        return sub("SNAM", b);
    };
    auto mk_ref = [&](const char *t, u32 fid, u32 base, f32 x, f32 y, f32 z, Bytes extra = {}) -> Bytes {
        return record(t, esm::REC_PERSISTENT, fid,
                      cat({sub("NAME", pod(base)), extra, sub("DATA", floats({x, y, z, 0, 0, 0}))}));
    };

    Bytes g_lctn = group(label_tag("LCTN"), 0, cat({record("LCTN", 0, LOC_A, sub("EDID", zs("LocA"))),
                                                    record("LCTN", 0, LOC_B, sub("EDID", zs("LocB")))}));
    Bytes g_spel = group(label_tag("SPEL"), 0, record("SPEL", 0, SPEL_ST, sub("EDID", zs("StartSpell"))));
    Bytes g_weap = group(label_tag("WEAP"), 0, record("WEAP", 0, WEAP_SW, sub("EDID", zs("TestSword"))));
    Bytes g_fact = group(label_tag("FACT"), 0, cat({record("FACT", 0, FACT_A, sub("EDID", zs("FactA"))),
                                                    record("FACT", 0, FACT_B, sub("EDID", zs("FactB")))}));
    Bytes g_misc = group(label_tag("MISC"), 0, cat({record("MISC", 0, ITEM_A, sub("EDID", zs("ItemA"))),
                                                    record("MISC", 0, ITEM_B, sub("EDID", zs("ItemB")))}));
    Bytes g_stat = group(label_tag("STAT"), 0, cat({record("STAT", 0, STAT_BOX, sub("EDID", zs("BoxStat"))),
                                                    record("STAT", 0, STAT_DYN, sub("EDID", zs("DynStat")))}));
    Bytes g_npc  = group(label_tag("NPC_"), 0, cat({
        record("NPC_", 0, NPC_PLR, cat({sub("EDID", zs("Player")), mk_acbs(0, 1), mk_dnam(50, 50, 50), sub("SPLO", pod(SPEL_ST))})),
        record("NPC_", 0, NPC_A, cat({sub("EDID", zs("NpcA")), mk_acbs(0, 1), mk_dnam(50, 50, 50), sub("SPLO", pod(SPEL_ST)), mk_snam(FACT_A, 0)})),
        record("NPC_", 0, NPC_B, cat({sub("EDID", zs("NpcB")), mk_acbs(0, 1), mk_dnam(50, 50, 50)})),
    }));
    Bytes flst_empty = group(label_tag("FLST"), 0, record("FLST", 0, 0x00090090u, sub("EDID", zs("DummyFlst"))));
    // Hold-position package for Scene.Stop AI test
    Bytes pkdt(12, 0);
    pkdt[4] = 18; // Hold Position
    Bytes g_pack = group(label_tag("PACK"), 0, record("PACK", 0, PK_SCEN, cat({sub("EDID", zs("SceneHold")), sub("PKDT", pkdt)})));

    Bytes qdnam(12, 0);
    Bytes ctda_impossible(32, 0);
    {
        // GetIsID(0x00099999) == 1 (no ref matches -> required alias stays empty -> Quest.Start aborts!)
        u16 fn = OSK_CF_GET_IS_ID;
        f32 one = 1.f;
        u32 p1 = 0x00099999u;
        std::memcpy(&ctda_impossible[4], &one, 4);
        std::memcpy(&ctda_impossible[8], &fn, 2);
        std::memcpy(&ctda_impossible[12], &p1, 4);
    }
    Bytes ctda_npc_a = ctda_impossible; // GetIsID(NpcA) == 1
    std::memcpy(&ctda_npc_a[12], &NPC_A, 4);
    Bytes ctda_npc_b = ctda_impossible;
    std::memcpy(&ctda_npc_b[12], &NPC_B, 4);
    Bytes g_qust = group(label_tag("QUST"), 0, cat({
        record("QUST", 0, Q_NEAR, cat({sub("EDID", zs("NearQ")), sub("DNAM", qdnam),
                                       sub("ALST", pod((u32)0)), sub("FNAM", pod((u32)0x20)), sub("CTDA", ctda_npc_b), sub("ALED", Bytes{})})),
        record("QUST", 0, Q_HOST, cat({sub("EDID", zs("AuditQ")), sub("DNAM", qdnam), mk_vmad_script("AuditHarness"),
                                       sub("ALST", pod((u32)0)), sub("ALFR", pod(REF_NPC1)), sub("ALED", Bytes{})})),
        record("QUST", 0, Q_FAIL, cat({sub("EDID", zs("FailQ")), sub("DNAM", qdnam),
                                       sub("ALST", pod((u32)0)), sub("CTDA", ctda_impossible), sub("ALED", Bytes{})})),
        record("QUST", 0, Q_EXT, cat({sub("EDID", zs("ExtQ")), sub("DNAM", qdnam),
                                      sub("ALST", pod((u32)0)), sub("ALFR", pod(REF_NPC1)), sub("ALED", Bytes{})})),
        // Q_LIVE: alias 0 = external Q_EXT.0 (converter statically resolves to REF_NPC1), alias 1 = loc of alias 0 (statically LOC_A)
        record("QUST", 0, Q_LIVE, cat({sub("EDID", zs("LiveQ")), sub("DNAM", qdnam),
                                       sub("ALST", pod((u32)0)), sub("ALEQ", pod(Q_EXT)), sub("ALEA", pod((u32)0)), sub("ALED", Bytes{}),
                                       sub("ALLS", pod((u32)1)), sub("ALFA", pod((u32)0)), sub("ALED", Bytes{})})),
        record("QUST", 0, Q_NAMED, cat({sub("EDID", zs("NamedQ")), sub("DNAM", qdnam),
                                        sub("ALST", pod((u32)0)), sub("ALFR", pod(REF_NPC1)), sub("CTDA", ctda_impossible), sub("ALED", Bytes{})})),
        record("QUST", 0, Q_NAMED2, cat({sub("EDID", zs("NamedQ2")), sub("DNAM", qdnam),
                                         sub("ALST", pod((u32)0)), sub("FNAM", pod((u32)OSK_QALIAS_F_OPTIONAL)), sub("ALFR", pod(REF_NPC1)), sub("CTDA", ctda_impossible), sub("ALED", Bytes{}),
                                         sub("ALST", pod((u32)1)), sub("ALFR", pod(REF_NPC1)), sub("CTDA", ctda_npc_a), sub("ALED", Bytes{})})),
        // Q_ALFI: alias 0 forces into alias 1 (ALFI)
        record("QUST", 0, Q_ALFI, cat({sub("EDID", zs("AlfiQ")), sub("DNAM", qdnam),
                                       sub("ALST", pod((u32)0)), sub("ALFR", pod(REF_NPC1)), sub("ALFI", pod((u32)1)), sub("ALED", Bytes{}),
                                       sub("ALST", pod((u32)1)), sub("FNAM", pod((u32)OSK_QALIAS_F_OPTIONAL)), sub("ALED", Bytes{})})),
    }));
    // Scene on Q_HOST with 1 phase, 1 package action (PK_SCEN) on alias 0 (REF_NPC1), and 1 timer action (10s)
    Bytes g_scen = group(label_tag("SCEN"), 0,
                         record("SCEN", 0, SC_TEST,
                                cat({sub("EDID", zs("AuditScene")), sub("PNAM", pod(Q_HOST)),
                                     sub("ALID", pod((u32)0)), sub("LNAM", pod((u32)0)), sub("DNAM", pod((u32)0)),
                                     sub("HNAM", Bytes{}), sub("NAM0", zs("P0")), sub("HNAM", Bytes{}),
                                     sub("ANAM", pod((u16)OSK_SCEN_ACT_PACKAGE)), sub("ALID", pod((u32)0)),
                                     sub("INAM", pod((u32)1)), sub("SNAM", pod((u32)0)), sub("ENAM", pod((u32)0)),
                                     sub("PNAM", pod(PK_SCEN)), sub("ANAM", Bytes{}),
                                     sub("ANAM", pod((u16)OSK_SCEN_ACT_TIMER)), sub("INAM", pod((u32)2)),
                                     sub("SNAM", pod((u32)0)), sub("ENAM", pod((u32)0)), sub("SNAM", pod(10.f)),
                                     sub("ANAM", Bytes{})})));

    Bytes xloc20(20, 0); xloc20[0] = 25;
    Bytes pcell = record("CELL", esm::REC_PERSISTENT, CELL_E, sub("DATA", pod((u16)0)));
    Bytes children = cat({
        mk_ref("REFR", REF_CYC1, STAT_BOX, 0, 0, 0, mk_xesp(REF_CYC2, 1)),
        mk_ref("REFR", REF_CYC2, STAT_BOX, 0, 0, 0, mk_xesp(REF_CYC1, 1)),
        mk_ref("REFR", REF_LOCK, STAT_BOX, 0, 0, 0, sub("XLOC", xloc20)),
        mk_ref("ACHR", REF_NPC1, NPC_A, 10, 0, 0, sub("XLCN", pod(LOC_A))),
        mk_ref("ACHR", REF_NPC2, NPC_B, 20, 0, 0, sub("XLCN", pod(LOC_B))),
        mk_ref("REFR", REF_CART, STAT_BOX, 100, 100, 0),
        mk_ref("ACHR", REF_HORS, NPC_B, 100, 260, 0),
    });
    Bytes pchildren = group(CELL_E, esm::GRP_CELL_CHILDREN, group(CELL_E, esm::GRP_CELL_PERSISTENT, children));
    Bytes wrld = record("WRLD", 0, WRLD_T, sub("EDID", zs("Tamriel")));
    Bytes g_wrld = group(label_tag("WRLD"), 0, cat({wrld, group(WRLD_T, esm::GRP_WORLD_CHILDREN, cat({pcell, pchildren}))}));
    Bytes plugin = cat({tes4(esm::REC_MASTER, {}), g_lctn, g_spel, g_weap, g_fact, g_misc, g_stat, g_npc, flst_empty, g_pack, g_qust, g_scen, g_wrld});

    esm::LoadOrder lo;
    std::string err;
    CHECK(lo.add_bytes("audit.esm", std::move(plugin), &err) && lo.build(&err));
    rec::Result rr;
    rec::Options ro;
    CHECK(rec::convert_records(lo, nullptr, ro, rr, &err));
    ai::Result ar;
    CHECK(ai::convert_ai(lo, ar, &err));

    script::Compiler comp;
    for (auto &o : objs) {
        pexb::Writer w;
        auto bytes = w.build(o);
        auto f = std::make_unique<pex::File>();
        CHECK(pex::parse(bytes.data(), bytes.size(), *f, &err));
        comp.add(std::move(f));
    }
    CHECK(comp.compile(&err));
    script::VmadStats vs;
    std::vector<u8> bind = script::build_bindings(lo, comp, vs);
    std::map<u32, const script::ClassInfo *> by_id;
    for (auto *c : comp.classes()) by_id[c->name_id] = c;
    auto index = comp.index_payload();

    std::vector<u8> vm_mem(2u << 20);
    OskQuestVmUser vmu{nullptr};
    OskScriptConfig scfg{};
    scfg.mem = vm_mem.data(); scfg.mem_size = vm_mem.size();
    scfg.max_instances = 64; scfg.max_stacks = 16; scfg.max_strings = 256; scfg.max_arrays = 16;
    scfg.load_class = [](void *u, u32 cid, u64, u32 *sz) -> const void * {
        auto *m = (std::map<u32, const script::ClassInfo *> *)u;
        auto it = m->find(cid);
        if (it == m->end()) return nullptr;
        *sz = (u32)it->second->payload.size();
        return it->second->payload.data();
    };
    scfg.loader_user = &by_id;
    scfg.form_is_a = osk_quest_vm_form_is_a;
    scfg.attach_on_demand = osk_quest_vm_attach_on_demand;
    scfg.host_user = &vmu;
    OskScriptVM *vm = osk_script_vm_create(&scfg, index.data(), (u32)index.size());
    CHECK(vm != nullptr);

    auto find_tab = [&](const std::vector<world::Payload> &pl, const char *tag4) -> const void * {
        u64 k = rec::table_key(OSK_FOURCC(tag4[0], tag4[1], tag4[2], tag4[3]));
        for (const auto &p : pl) if (p.key == k) return p.bytes.data();
        return nullptr;
    };
    OskQuestConfig qc{};
    osk_quest_default_config(&qc);
    qc.vm = vm;
    qc.bindings = bind.data();
    qc.instant_scenes = 0;
    qc.start_slice_us = 10000;
    qc.tables.qust = find_tab(rr.payloads, "QUST");
    qc.tables.refl = find_tab(rr.payloads, "REFL");
    qc.tables.lctn = find_tab(rr.payloads, "LCTN");
    qc.tables.fdir = find_tab(rr.payloads, "FDIR");
    qc.tables.npc  = find_tab(rr.payloads, "NPC_");
    qc.tables.fact = find_tab(rr.payloads, "FACT");
    qc.tables.flst = find_tab(rr.payloads, "FLST");
    qc.tables.strp = find_tab(rr.payloads, "STRP");
    qc.tables.cndp = find_tab(rr.payloads, "CNDP");
    qc.tables.qcnd = find_tab(rr.payloads, "QCND");
    qc.tables.scen = find_tab(rr.payloads, "SCEN");
    qc.tables.strd = find_tab(rr.payloads, "STRD");
    qc.tables.pkai = find_tab(ar.payloads, "PKAI");
    qc.tables.scap = find_tab(ar.payloads, "SCAP");
    qc.tables.qafi = find_tab(ar.payloads, "QAFI");
    std::vector<u8> qmem(osk_quest_sys_mem_size(&qc));
    qc.mem = qmem.data(); qc.mem_size = qmem.size();
    OskQuestSys *qs = osk_quest_sys_create(&qc);
    CHECK(qs != nullptr);
    vmu.sys = qs;

    f32 p0[3] = {0.f, 0.f, 0.f};
    osk_quest_sys_set_player(qs, p0, WRLD_T, 0);
    CHECK(osk_quest_start(qs, Q_HOST));
    osk_quest_sys_update(qs, 0.05f, 0);
    OskScriptInst hi = osk_script_instance_find(vm, Q_HOST, 0, osk_script_name(vm, "AuditHarness"));
    CHECK(hi != 0);
    auto get_i = [&](OskScriptInst in, const char *vn) -> s32 {
        OskScriptValue v{};
        return osk_script_instance_get_var(vm, in, osk_script_name(vm, vn), &v) == OSK_OK ? v.v.i : -999;
    };

    // Item 1: cyclic enable-parent chain must terminate cleanly without stack overflow
    int cyc_dis = osk_quest_ref_disabled(qs, REF_CYC1);
    CHECK(cyc_dis == 0 || cyc_dis == 1);

    // Item 2: deferred Quest.Start() returning false on abort (both sync-in-slice and latent across updates)
    {
        // an alias with a named reference heeds its conditions as well (Compelling Tribute's steward, each hold's own chest)
        (void)osk_quest_start(qs, Q_NAMED), (void)osk_quest_start(qs, Q_NAMED2);
        for (int i = 0; i < 20; i++) osk_quest_sys_update(qs, 0.05f, 0);
        CHECK(!osk_quest_is_running(qs, Q_NAMED));
        CHECK(osk_quest_is_running(qs, Q_NAMED2) && osk_quest_alias_ref(qs, Q_NAMED2, 0) == 0 && osk_quest_alias_ref(qs, Q_NAMED2, 1) == REF_NPC1);
        CHECK(osk_q_start_deferred(qs, Q_FAIL, nullptr) == 0);
        CHECK(!osk_quest_is_running(qs, Q_FAIL));
        // Now via Papyrus Quest.Start() with 0 remaining slice budget -> truly latent, aborted on next update!
        qs->start_left_us = 0;
        OskScriptValue qarg = osk_script_obj(Q_FAIL, 0);
        osk_script_call(vm, hi, osk_script_name(vm, "StartFailQuest"), &qarg, 1);
        osk_script_run(vm, 0.f, 0, 0);
        CHECK(get_i(hi, "start_res") == -1); // still waiting latently
        osk_quest_sys_update(qs, 0.05f, 0);  // runs job, aborts Q_FAIL, resumes waiter with false!
        CHECK(get_i(hi, "start_res") == 0);
        CHECK(!osk_quest_is_running(qs, Q_FAIL));
    }

    // Item 2a: a start a script waits for goes before the ones the story manager queued earlier, however small a frame's share
    {
        const u32 slice = qs->cfg.start_slice_us;
        osk_quest_sys_set_start_slice(qs, 1);
        for (u32 q : {Q_EXT, Q_ALFI, Q_NEAR}) CHECK(osk_q_start_deferred(qs, q, nullptr) == 2);
        OskScriptValue qarg = osk_script_obj(Q_FAIL, 0);
        osk_script_call(vm, hi, osk_script_name(vm, "StartFailQuest"), &qarg, 1);
        osk_script_run(vm, 0.f, 0, 0);
        CHECK(qs->nstart_jobs == 4 && qs->nstart_waiters == 1);
        osk_quest_sys_update(qs, 0.05f, 0);
        CHECK(qs->nstart_waiters == 0 && get_i(hi, "start_res") == 0);
        for (int i = 0; i < 200 && qs->nstart_jobs; i++) osk_quest_sys_update(qs, 0.05f, 0);
        CHECK(!qs->nstart_jobs && osk_quest_is_running(qs, Q_EXT) && osk_quest_is_running(qs, Q_ALFI));
        for (u32 q : {Q_EXT, Q_ALFI, Q_NEAR}) osk_quest_stop(qs, q);
        osk_quest_sys_set_start_slice(qs, slice);
    }

    // Item 2b: an alias "in loaded area" takes nobody from another town, and the one who is near
    {
        f32 far_off[3] = {80000.f, 0.f, 0.f};
        osk_quest_sys_set_player(qs, far_off, WRLD_T, 0);
        (void)osk_quest_start(qs, Q_NEAR);
        for (int i = 0; i < 10; i++) osk_quest_sys_update(qs, 0.05f, 0);
        CHECK(!osk_quest_is_running(qs, Q_NEAR));
        osk_quest_sys_set_player(qs, p0, WRLD_T, 0);
        (void)osk_quest_start(qs, Q_NEAR);
        for (int i = 0; i < 10; i++) osk_quest_sys_update(qs, 0.05f, 0);
        const u32 who = osk_quest_alias_ref(qs, Q_NEAR, 0);
        CHECK(osk_quest_is_running(qs, Q_NEAR) && (who == REF_NPC2 || who == REF_HORS));
        osk_quest_stop(qs, Q_NEAR);
    }

    // Item 3: quest save load does NOT clobber alias via force_into, and guards truncated saves against OOB/spin
    {
        CHECK(osk_quest_start(qs, Q_ALFI));
        CHECK(osk_quest_alias_ref(qs, Q_ALFI, 0) == REF_NPC1);
        CHECK(osk_quest_alias_ref(qs, Q_ALFI, 1) == REF_NPC1); // forced by ALFI on start
        // Explicitly force alias 1 to REF_NPC2 after start
        osk_quest_alias_force(qs, Q_ALFI, 1, REF_NPC2);
        CHECK(osk_quest_alias_ref(qs, Q_ALFI, 1) == REF_NPC2);
        std::vector<u8> sbuf(256 * 1024);
        u32 sn = osk_quest_save(qs, sbuf.data(), (u32)sbuf.size());
        CHECK(sn > 0);
        CHECK(osk_quest_load(qs, sbuf.data(), sn) == OSK_OK);
        // Alias 1 MUST still be REF_NPC2 (not clobbered back to REF_NPC1 by ALFI force_into!)
        CHECK(osk_quest_alias_ref(qs, Q_ALFI, 0) == REF_NPC1);
        CHECK(osk_quest_alias_ref(qs, Q_ALFI, 1) == REF_NPC2);
        // Re-fetch harness instance after load
        hi = osk_script_instance_find(vm, Q_HOST, 0, osk_script_name(vm, "AuditHarness"));
        CHECK(hi != 0);
        // Truncated save with huge nd count must fail fast with OSK_ERR_FORMAT
        std::vector<u8> corrupt(sbuf.begin(), sbuf.begin() + 48);
        u32 magic = OSK_FOURCC('O', 'S', 'Q', 'S'), ver = 2, tot = (u32)corrupt.size();
        std::memcpy(&corrupt[0], &magic, 4);
        std::memcpy(&corrupt[4], &ver, 4);
        std::memcpy(&corrupt[8], &tot, 4);
        u32 one = 1, huge = 0xFFFFFFFFu;
        std::memcpy(&corrupt[32], &one, 4);  // nt = 1
        std::memcpy(&corrupt[44], &huge, 4); // truncated / huge count
        CHECK(osk_quest_load(qs, corrupt.data(), (u32)corrupt.size()) == OSK_ERR_FORMAT);
        // Reload valid save to continue remaining tests cleanly
        CHECK(osk_quest_load(qs, sbuf.data(), sn) == OSK_OK);
        hi = osk_script_instance_find(vm, Q_HOST, 0, osk_script_name(vm, "AuditHarness"));
    }

    // Item 4: live OSK_QFILL_EXTERNAL and OSK_QFILL_LOC_OF_ALIAS override stale static resolved
    {
        CHECK(osk_quest_start(qs, Q_EXT));
        osk_quest_alias_force(qs, Q_EXT, 0, REF_NPC2); // change external quest's alias from static REF_NPC1 -> REF_NPC2 (in LOC_B)
        CHECK(osk_quest_start(qs, Q_LIVE));
        CHECK(osk_quest_alias_ref(qs, Q_LIVE, 0) == REF_NPC2); // NOT stale static REF_NPC1!
        CHECK(osk_quest_alias_ref(qs, Q_LIVE, 1) == LOC_B);    // NOT stale static LOC_A!
    }

    // Item 5: osk_q_tether failed re-tether preserves slot + osk_q_cart_matrix zero-length guard
    {
        osk_q_tether(qs, REF_CART, REF_HORS);
        CHECK(qs->ntethers == 1 && qs->tethers[0].cart == REF_CART && qs->tethers[0].horse == REF_HORS);
        osk_q_tether(qs, REF_CART, 0x00099999u); // invalid horse: must fail without corrupting slot or ntethers!
        CHECK(qs->ntethers == 1 && qs->tethers[0].cart == REF_CART && qs->tethers[0].horse == REF_HORS);
        // Set collinear pitch=pi/2, roll=pi/2 and run update: resulting RefState rot must stay finite (no NaN)
        qs->tethers[0].rot[0] = 1.5707963f;
        qs->tethers[0].rot[1] = 1.5707963f;
        qs->tethers[0].rot[2] = 0.f;
        osk_quest_sys_update(qs, 0.016f, 0);
        RefState *cr = osk_q_ref(qs, REF_CART, 0);
        CHECK(cr && std::isfinite(cr->rot[0]) && std::isfinite(cr->rot[1]) && std::isfinite(cr->rot[2]));
    }

    // Item 6: ActorValue base flag in osk_quest_actor_value, OSK_CF_GET_BASE_ACTOR_VALUE, and ResetHealthAndLimbs
    {
        f32 cur = 0.f, base = 0.f;
        osk_q_av_mod(qs, REF_NPC1, OSK_AV_IDX_HEALTH, -40.f);
        CHECK(osk_quest_actor_value(qs, REF_NPC1, OSK_AV_IDX_HEALTH, 0, &cur) && std::fabs(cur - 10.f) < 1e-3f);
        CHECK(osk_quest_actor_value(qs, REF_NPC1, OSK_AV_IDX_HEALTH, 1, &base) && std::fabs(base - 50.f) < 1e-3f);
        { /* the game takes it over when the actor comes near, and only once */
            f32 full = 70.f, hurt = 0.f;
            osk_quest_actor_value_take(qs, REF_NPC1, OSK_AV_IDX_HEALTH, &full, &hurt);
            CHECK(full == 70.f && std::fabs(hurt - 40.f) < 1e-3f);
            osk_quest_actor_value_take(qs, REF_NPC1, OSK_AV_IDX_HEALTH, &full, &hurt);
            CHECK(full == 70.f && hurt == 0.f);
            osk_q_av_mod(qs, REF_NPC1, OSK_AV_IDX_HEALTH, -40.f);
        }
        // Condition OSK_CF_GET_BASE_ACTOR_VALUE == 50 must pass even while current health is 10!
        OskRecCond c{};
        c.op = OSK_COND_EQ; c.func = OSK_CF_GET_BASE_ACTOR_VALUE; c.value.f = 50.f; c.param1 = OSK_AV_IDX_HEALTH;
        OskCondCtx ctx{Q_HOST, REF_NPC1, OSK_PLAYER_REF, nullptr, 0, 0, 0};
        CHECK(osk_quest_cond_eval_list(qs, &c, 1, &ctx) == 1);
        // ResetHealthAndLimbs restores damaged health back to base (50)
        OskScriptValue a1 = osk_script_obj(REF_NPC1, 0);
        osk_script_call(vm, hi, osk_script_name(vm, "TestHealAndRes"), &a1, 1);
        osk_quest_sys_update(qs, 0.01f, 0);
        CHECK(osk_quest_actor_value(qs, REF_NPC1, OSK_AV_IDX_HEALTH, 0, &cur) && std::fabs(cur - 50.f) < 1e-3f);
    }

    // Item 7a: RemoveSpell removes starting/base spells (player + NPC, native + condition)
    {
        OskScriptValue args[2] = {osk_script_obj(OSK_PLAYER_REF, 0), osk_script_obj(SPEL_ST, 0)};
        osk_script_call(vm, hi, osk_script_name(vm, "TestSpell"), args, 2);
        osk_quest_sys_update(qs, 0.01f, 0);
        CHECK(get_i(hi, "has_sp1") == 1 && get_i(hi, "rem_sp") == 1 && get_i(hi, "has_sp2") == 0);
        // Also for NPC_A's base spell + OSK_CF_HAS_SPELL condition
        args[0] = osk_script_obj(REF_NPC1, 0);
        osk_script_call(vm, hi, osk_script_name(vm, "TestSpell"), args, 2);
        osk_quest_sys_update(qs, 0.01f, 0);
        CHECK(get_i(hi, "has_sp1") == 1 && get_i(hi, "rem_sp") == 1 && get_i(hi, "has_sp2") == 0);
        OskRecCond c{};
        c.op = OSK_COND_EQ; c.func = OSK_CF_HAS_SPELL; c.value.f = 0.f; c.param1 = SPEL_ST;
        OskCondCtx ctx{Q_HOST, REF_NPC1, OSK_PLAYER_REF, nullptr, 0, 0, 0};
        CHECK(osk_quest_cond_eval_list(qs, &c, 1, &ctx) == 1);
    }

    // Item 7a2: a spell the player has from a tome or a race is one that HasSpell knows, for the player alone
    {
        const auto old = qs->cfg.hooks.player_knows;
        qs->cfg.hooks.player_knows = [](void *, u32 spell) -> int { return spell == 0x00090011u; };
        CHECK(osk_quest_has_spell(qs, OSK_PLAYER_REF, 0x00090011u) && !osk_quest_has_spell(qs, OSK_PLAYER_REF, 0x00090012u));
        CHECK(!osk_quest_has_spell(qs, REF_NPC1, 0x00090011u));
        qs->cfg.hooks.player_knows = old;
    }

    // Item 7a4: who goes with the player is through the door in the same moment, and nobody who does not go with them
    {
        AiActor *a = &qs->ai[OSK_Q_AI_MAX - 1];
        const AiActor was = *a;
        const f32 pp[3] = {qs->player_pos[0], qs->player_pos[1], qs->player_pos[2]};
        const u32 pw = qs->player_world, pc = qs->player_cell;
        f32 np[3] = {0.f, 0.f, 0.f};
        u32 nw = 0, nc = 0;
        osk_quest_ref_position(qs, REF_NPC2, np, &nw, &nc);
        const f32 in[3] = {500.f, 500.f, 0.f}, out[3] = {9000.f, 9000.f, 50.f}, at0[3] = {600.f, 500.f, 0.f};
        qs->player_move_pending = 0;
        osk_quest_sys_set_player(qs, in, 0, 0xC001);
        osk_quest_put_ref(qs, REF_NPC2, at0, 0.f, 0, 0xC001);
        std::memset(a, 0, sizeof *a);
        a->ref = REF_NPC2, a->proc = OSK_AIPROC_FOLLOW, a->target = OSK_PLAYER_REF, a->used = 1;
        f32 at[3] = {0.f, 0.f, 0.f};
        u32 w = 0, c = 0;
        osk_quest_sys_set_player(qs, out, 0x3C, 0);
        CHECK(osk_quest_ref_position(qs, REF_NPC2, at, &w, &c) && !c && w == 0x3C && std::fabs(at[0] - out[0]) < 200.f && std::fabs(at[1] - out[1]) < 200.f);
        a->proc = OSK_AIPROC_TRAVEL;
        osk_quest_sys_set_player(qs, in, 0, 0xC001);
        CHECK(osk_quest_ref_position(qs, REF_NPC2, at, &w, &c) && !c && w == 0x3C);
        *a = was;
        osk_quest_put_ref(qs, REF_NPC2, np, 0.f, nw, nc);
        std::memcpy(qs->player_pos, pp, sizeof pp), qs->player_world = pw, qs->player_cell = pc;
    }

    // Item 7a3: Reset brings back one who fell, whole and where the script wants them (a siege's reinforcements)
    {
        const OskQuestCallbacks old = qs->cb;
        static u32 stood_up;
        stood_up = 0;
        qs->cb.action = [](void *, int what, u32 a, u32, u32, const f32 *, u32, const char *) -> int {
            if (what == OSK_QDO_RESPAWN) stood_up = a;
            return 1;
        };
        OskScriptValue a2[2] = {osk_script_obj(REF_NPC2, 0), osk_script_obj(REF_CART, 0)};
        osk_script_call(vm, hi, osk_script_name(vm, "TestReset"), a2, 2);
        osk_quest_sys_update(qs, 0.01f, 0);
        CHECK(!stood_up); // nobody fell yet
        osk_quest_actor_killed(qs, REF_NPC2, OSK_PLAYER_REF);
        osk_quest_sys_update(qs, 0.01f, 0);
        CHECK(osk_quest_ref_dead(qs, REF_NPC2));
        osk_script_call(vm, hi, osk_script_name(vm, "TestReset"), a2, 2);
        osk_quest_sys_update(qs, 0.01f, 0);
        f32 at[3] = {0.f, 0.f, 0.f}, cart[3] = {0.f, 0.f, 0.f};
        CHECK(!osk_quest_ref_dead(qs, REF_NPC2) && stood_up == REF_NPC2);
        CHECK(osk_quest_ref_position(qs, REF_NPC2, at, nullptr, nullptr) && osk_quest_ref_position(qs, REF_CART, cart, nullptr, nullptr) && std::fabs(at[0] - cart[0]) < 1.f && std::fabs(at[1] - cart[1]) < 1.f);
        qs->cb = old;
    }

    // Item 7b: Location.SetCleared(false) clears the cleared flag
    {
        OskScriptValue a1 = osk_script_obj(LOC_A, 0);
        osk_script_call(vm, hi, osk_script_name(vm, "TestLocClear"), &a1, 1);
        osk_quest_sys_update(qs, 0.01f, 0);
        CHECK(get_i(hi, "loc_clr1") == 1 && get_i(hi, "loc_clr2") == 0);
    }

    // Item 7c: RemoveAllInventoryEventFilters clears individual filter entries
    {
        OskScriptInst fp = osk_script_instance_create(vm, OSK_PLAYER_REF, 0, osk_script_name(vm, "FilterPlayer"));
        CHECK(fp != 0);
        OskScriptValue args[2] = {osk_script_obj(ITEM_A, 0), osk_script_obj(ITEM_B, 0)};
        osk_script_call(vm, fp, osk_script_name(vm, "SetupFilters"), args, 2);
        osk_quest_sys_update(qs, 0.01f, 0);
        // ItemA was cleared before ItemB was added -> must NOT trigger OnItemAdded!
        osk_q_item_move(qs, ITEM_A, 1, 0, OSK_PLAYER_REF);
        osk_quest_sys_update(qs, 0.01f, 0);
        CHECK(get_i(fp, "heard") == 0);
        // ItemB IS filtered -> MUST trigger OnItemAdded!
        osk_q_item_move(qs, ITEM_B, 1, 0, OSK_PLAYER_REF);
        osk_quest_sys_update(qs, 0.01f, 0);
        CHECK(get_i(fp, "heard") == 1);
    }

    // Item 7c2: what the player puts into a container is told to the container's scripts (Viola's ring, Favor019)
    {
        const u32 cupboard = 0x00ABCD01u;
        OskScriptInst in = osk_script_instance_create(vm, cupboard, 0, osk_script_name(vm, "FilterPlayer"));
        CHECK(in != 0);
        osk_quest_item_stored(qs, ITEM_A, 1, cupboard);
        osk_quest_sys_update(qs, 0.01f, 0);
        CHECK(get_i(in, "heard") == 1);
        osk_quest_item_stored(qs, ITEM_A, 0, cupboard);
        osk_quest_sys_update(qs, 0.01f, 0);
        CHECK(get_i(in, "heard") == 1);
    }

    // Item 7c3: a quest's own piece that the player takes off: its scripts hear it, and the player's
    {
        const u32 ring = osk_q_place(qs, ITEM_B, OSK_PLAYER_REF);
        CHECK(ring != 0);
        osk_q_ref_set_container(qs, ring, OSK_PLAYER_REF);
        OskScriptInst in = osk_script_instance_create(vm, ring, 0, osk_script_name(vm, "FilterPlayer"));
        OskScriptInst me = osk_script_instance_find(vm, OSK_PLAYER_REF, 0, osk_script_name(vm, "FilterPlayer"));
        CHECK(in != 0 && me != 0);
        const int was = get_i(me, "heard");
        osk_quest_object_unequipped(qs, OSK_PLAYER_REF, ITEM_B, 0);
        osk_quest_sys_update(qs, 0.01f, 0);
        CHECK(get_i(in, "heard") == 100 && get_i(me, "heard") == was + 100);
    }

    // Item 7d: IsLocked / GetLocked falls back to ESM XLOC lock data, still honors Lock(false)
    {
        OskRecCond c{};
        c.op = OSK_COND_EQ; c.func = OSK_CF_GET_LOCKED; c.value.f = 1.f;
        OskCondCtx ctx{Q_HOST, REF_LOCK, OSK_PLAYER_REF, nullptr, 0, 0, 0};
        CHECK(osk_quest_cond_eval_list(qs, &c, 1, &ctx) == 1);
        OskScriptValue a1 = osk_script_obj(REF_LOCK, 0);
        osk_script_call(vm, hi, osk_script_name(vm, "TestLock"), &a1, 1);
        osk_quest_sys_update(qs, 0.01f, 0);
        CHECK(get_i(hi, "locked1") == 1 && get_i(hi, "locked2") == 0);
        CHECK(osk_quest_cond_eval_list(qs, &c, 1, &ctx) == 0);
    }

    // Item 7d2: what the player gives, sells or drops is told to the one who gets it; the reference a dropped thing was
    // comes back with it
    {
        const u32 trader = 0x00ABCD02u;
        OskScriptInst in = osk_script_instance_create(vm, trader, 0, osk_script_name(vm, "FilterPlayer"));
        CHECK(in != 0);
        const u32 thing = osk_q_place(qs, ITEM_A, OSK_PLAYER_REF);
        osk_q_ref_set_container(qs, thing, OSK_PLAYER_REF);
        osk_quest_item_left(qs, ITEM_A, 1, 0); // dropped
        CHECK(thing && osk_q_ref_container(qs, thing) == 0);
        osk_quest_item_taken(qs, 0, ITEM_A, 1, 0, 4); // picked up again
        CHECK(osk_q_ref_container(qs, thing) == OSK_PLAYER_REF);
        osk_quest_item_left(qs, ITEM_A, 1, trader);
        osk_quest_sys_update(qs, 0.01f, 0);
        CHECK(osk_q_ref_container(qs, thing) == trader && get_i(in, "heard") == 1);
        osk_quest_item_left(qs, ITEM_A, 0, trader);
        osk_quest_sys_update(qs, 0.01f, 0);
        CHECK(get_i(in, "heard") == 1);
    }

    // Item 7e: Utility.WaitGameTime waits against game clock (wakes on osk_quest_wait, not short dt)
    {
        osk_script_call(vm, hi, osk_script_name(vm, "TestWaitGame"), nullptr, 0);
        osk_quest_sys_update(qs, 0.1f, 0);
        CHECK(get_i(hi, "wait_done") == 0);
        osk_quest_wait(qs, 2.0f); // advance game clock by 2 hours!
        osk_quest_sys_update(qs, 0.01f, 0);
        CHECK(get_i(hi, "wait_done") == 1);
    }

    // Item 7f: Actor.Resurrect restores alive state + health + clears bleedout
    {
        osk_quest_actor_bleedout(qs, REF_NPC2);
        OskScriptValue a1 = osk_script_obj(REF_NPC2, 0);
        osk_script_call(vm, hi, osk_script_name(vm, "TestKillAndRes"), &a1, 1);
        osk_quest_sys_update(qs, 0.01f, 0);
        f32 hp = 0.f;
        CHECK(!osk_quest_ref_dead(qs, REF_NPC2));
        CHECK(!osk_quest_actor_bleeding(qs, REF_NPC2));
        CHECK(osk_quest_actor_value(qs, REF_NPC2, OSK_AV_IDX_HEALTH, 0, &hp) && std::fabs(hp - 50.f) < 1e-3f);
    }

    // Item 7g: RemoveFromAllFactions clears dynamic KV_FACTION entries as well as base factions
    {
        OskScriptValue args[2] = {osk_script_obj(REF_NPC1, 0), osk_script_obj(FACT_B, 0)};
        osk_script_call(vm, hi, osk_script_name(vm, "TestFactions"), args, 2);
        osk_quest_sys_update(qs, 0.01f, 0);
        CHECK(get_i(hi, "in_fac1") == 1 && get_i(hi, "in_fac2") == 0);
        CHECK(!osk_quest_in_faction(qs, REF_NPC1, FACT_A));
        CHECK(!osk_quest_in_faction(qs, REF_NPC1, FACT_B));
    }

    // Item 7h: GetEquippedWeapon checks player equipped inventory
    {
        struct EqCtx { u32 weap; } eq{WEAP_SW};
        OskQuestItemFns itf{};
        itf.user = &eq;
        itf.equipped = [](void *u, u32 actor, u32 item) -> int {
            if (actor != OSK_PLAYER_REF) return -1;
            return item == ((EqCtx *)u)->weap ? 1 : 0;
        };
        osk_quest_sys_set_item_fns(qs, &itf);
        osk_script_call(vm, hi, osk_script_name(vm, "TestEqWeap"), nullptr, 0);
        osk_quest_sys_update(qs, 0.01f, 0);
        CHECK((u32)get_i(hi, "eq_weap") == WEAP_SW);
        osk_quest_sys_set_item_fns(qs, nullptr);
    }

    // Item 7i: FindClosestReferenceOfType scans qs->refs[] and finds PlaceAtMe dynamic refs
    {
        OskScriptValue a1 = osk_script_obj(STAT_DYN, 0);
        osk_script_call(vm, hi, osk_script_name(vm, "TestPlaceAndFind"), &a1, 1);
        osk_quest_sys_update(qs, 0.01f, 0);
        CHECK((u32)get_i(hi, "found_ref") >= OSK_DYN_REF_BASE);
    }

    // Item 7j: Scene.Stop() notifies actor AI so actors don't stay stuck in scene packages
    {
        CHECK(osk_quest_scene_start(qs, SC_TEST) == 1);
        osk_quest_sys_update(qs, 0.1f, 0);
        osk_quest_ai_evaluate(qs, REF_NPC1);
        CHECK(osk_quest_ai_current_package(qs, REF_NPC1) == PK_SCEN);
        osk_quest_scene_stop(qs, SC_TEST);
        // Immediately after Scene.Stop(), REF_NPC1 must no longer be running PK_SCEN!
        CHECK(osk_quest_ai_current_package(qs, REF_NPC1) != PK_SCEN);
    }

    osk_quest_sys_destroy(qs);
    osk_script_vm_destroy(vm);
}

// "Its place is in this hold" asked of a place itself, as the search for a location alias does (the bandit camp of
// Eastmarch the ship captain sends him to): a town is in its hold, the hold is not in the town, a dungeon elsewhere is not.
static void test_location_in_hold() {
    Env e;
    CHECK(setup(e));
    if (!e.qs) return;
    const struct { u32 place, in; int want; } k[] = {{LOC3, LOC2, 1}, {LOC2, LOC2, 1}, {LOC2, LOC3, 0}, {LOC, LOC2, 0}};
    for (const auto &t : k) {
        OskRecCond c{};
        c.op = OSK_COND_EQ, c.func = OSK_CF_GET_IS_EDITOR_LOCATION, c.value.f = 1.f, c.param1 = t.in, c.param3 = -1;
        OskCondCtx ctx{};
        ctx.subject = t.place;
        CHECK(osk_quest_cond_eval_list(e.qs, &c, 1, &ctx) == t.want);
    }
    osk_quest_sys_destroy(e.qs);
    osk_script_vm_destroy(e.vm);
}

// A required alias that asks a fixed location for a reference of a type: the quest starts without it only when the tables
// hold no references for that location at all (nothing could ever fill it); a list without that type still stops the start.
static void test_location_without_list() {
    Env e;
    CHECK(setup(e));
    if (!e.qs) return;
    const OskRecLctn *no_list = (const OskRecLctn *)osk_rec_find(table(e, "LCTN"), LOC2), *list = (const OskRecLctn *)osk_rec_find(table(e, "LCTN"), LOC);
    CHECK(no_list && !no_list->refs.count && list && list->refs.count == 1);
    CHECK(osk_quest_start(e.qs, Q_NOLIST));
    run(e);
    CHECK(osk_quest_is_running(e.qs, Q_NOLIST) && osk_quest_alias_ref(e.qs, Q_NOLIST, 0) == LOC2 && !osk_quest_alias_ref(e.qs, Q_NOLIST, 1));
    osk_quest_start(e.qs, Q_NOTYPE);
    run(e);
    CHECK(!osk_quest_is_running(e.qs, Q_NOTYPE));
    osk_quest_sys_destroy(e.qs);
    osk_script_vm_destroy(e.vm);
}

// A long game creates and deletes more references than the table has rows: the rows of deleted ones are used again, the
// deleted ones stay deleted, and what was said about every other reference stays.
static void test_reference_rows_reused() {
    Env e;
    CHECK(setup(e, 1024));
    if (!e.qs) return;
    OskQuestSys *qs = e.qs;
    osk_quest_ref_set_locked(qs, REF_CHEST, 1);
    RefState *dead = osk_q_ref(qs, ACHR_BOSS, 1);
    CHECK(dead != nullptr);
    if (!dead) return;
    dead->flags |= RS_DEAD;
    std::vector<u32> kept, gone;
    for (u32 i = 0; i < qs->ref_cap * 3u; i++) {
        const u32 f = osk_q_place(qs, STAT, REF_MARKER);
        CHECK(f >= OSK_DYN_REF_BASE);
        if (!f) return;
        if (i % 64 == 0) {
            kept.push_back(f);
            osk_q_ref(qs, f, 1)->pos[2] = (f32)i;
        } else {
            gone.push_back(f);
            osk_q_ref(qs, f, 1)->flags |= RS_DELETED;
        }
        if (i % 16 == 0) osk_quest_sys_update(qs, 1.f / 60.f, 0);
    }
    CHECK(gone.size() > qs->ref_cap);
    osk_q_refs_reclaim(qs);
    CHECK(qs->ref_used < qs->ref_cap / 8);
    bool all = true;
    for (u32 f : gone) all = all && osk_q_ref_gone(qs, f) && osk_quest_ref_disabled(qs, f);
    CHECK(all);
    all = true;
    for (size_t i = 0; i < kept.size(); i++) {
        const RefState *r = osk_q_ref(qs, kept[i], 0);
        all = all && r && r->base == STAT && r->pos[2] == (f32)(i * 64) && !osk_q_ref_gone(qs, kept[i]) && !osk_quest_ref_disabled(qs, kept[i]);
    }
    CHECK(all);
    CHECK(osk_quest_ref_dead(qs, ACHR_BOSS) && (osk_q_ref(qs, REF_CHEST, 0)->flags & RS_LOCKED));
    CHECK(osk_q_ref(qs, gone[0], 1) && osk_quest_ref_disabled(qs, gone[0])); // a script that still holds it does not bring it back
    CHECK(!osk_q_ref_gone(qs, qs->next_dyn) && !osk_q_ref_gone(qs, REF_MARKER));
    const u32 next = osk_q_place(qs, STAT, REF_MARKER);
    CHECK(next && !osk_q_ref_gone(qs, next) && !osk_quest_ref_disabled(qs, next));
    osk_quest_sys_destroy(qs);
    osk_script_vm_destroy(e.vm);
}

// A levelled list placed by a script or an alias is an NPC (an item) of the player's level at once: what reads the
// reference's base afterwards (hostility, names, the app's actors) finds a record.
static u32 g_list_flags, g_list_none, g_list_player_level;
static int list_row(void *, u32 fourcc, u32 form, void *row, u32 cap) {
    if (fourcc != OSK_FOURCC('L', 'V', 'L', 'N') || (form != 0xC00 && form != 0xC01) || cap < sizeof(OskRecLvl)) return 0;
    OskRecLvl l{};
    l.flags = form == 0xC00 ? (u8)g_list_flags : (u8)0;
    l.chance_none = (u8)(form == 0xC00 ? g_list_none : 0);
    l.entries.first = form, l.entries.count = form == 0xC00 ? 3 : 1;
    std::memcpy(row, &l, sizeof l);
    return 1;
}
static u32 list_entries(void *, u32, OskRecList l, u32 width, u32 *out, u32 cap) {
    static const u32 outer[3][3] = {{1, NPC_DEER, 1}, {5, 0xC01, 1}, {30, NPC_RAIDER, 1}}, inner[1][3] = {{1, NPC_WOLF, 1}};
    if (width != 3 || l.count > cap) return 0;
    std::memcpy(out, l.first == 0xC00 ? outer[0] : inner[0], (size_t)l.count * 12);
    return l.count;
}
static s32 list_level(void *, u32) { return (s32)g_list_player_level; }
static void test_levelled_lists() {
    Env e;
    CHECK(setup(e, 1024));
    if (!e.qs) return;
    OskQuestCallbacks cb{};
    cb.form_row = list_row;
    cb.form_list = list_entries;
    osk_quest_sys_set_callbacks(e.qs, &cb);
    e.qs->avf.level = list_level;
    // the plugin has no LVLN record: name the two lists in the form directory of this test
    OskRecTableHeader *h = nullptr;
    std::vector<u8> dir;
    {
        const auto *t = (const OskRecTableHeader *)table(e, "FDIR");
        const u32 n = t->count + 2;
        const u32 *k = (const u32 *)((const u8 *)t + t->keys_offset), *r = (const u32 *)((const u8 *)t + t->rows_offset);
        std::map<u32, u32> all;
        for (u32 i = 0; i < t->count; i++) all[k[i]] = r[i];
        all[0xC00] = all[0xC01] = OSK_FOURCC('L', 'V', 'L', 'N');
        dir.resize(sizeof *t + (size_t)n * 8 + 64);
        h = (OskRecTableHeader *)dir.data();
        *h = *t;
        h->count = (u32)all.size();
        h->keys_offset = (u32)sizeof *t;
        h->rows_offset = h->keys_offset + h->count * 4;
        u32 i = 0;
        for (auto &kv : all) {
            std::memcpy(dir.data() + h->keys_offset + i * 4, &kv.first, 4);
            std::memcpy(dir.data() + h->rows_offset + i * 4, &kv.second, 4);
            i++;
        }
    }
    e.qs->t.fdir = dir.data();
    CHECK(osk_q_fdir(e.qs, 0xC00) == OSK_FOURCC('L', 'V', 'L', 'N') && osk_q_fdir(e.qs, NPC_WOLF) == OSK_FOURCC('N', 'P', 'C', '_'));
    auto made = [&](u32 level) {
        g_list_player_level = level;
        const u32 f = osk_q_place(e.qs, 0xC00, REF_MARKER);
        return f ? osk_quest_dynamic_base(e.qs, f) : 0u;
    };
    CHECK(made(1) == NPC_DEER);
    const u32 f = osk_q_place(e.qs, 0xC00, REF_MARKER);
    CHECK(f && !osk_quest_actor_hostile(e.qs, f));
    for (int i = 0; i < 8; i++) CHECK(made(12) == NPC_WOLF);  // the highest level reached, through a list in the list
    CHECK(made(40) == NPC_RAIDER);
    g_list_flags = 1;  // "from all levels up to the player's"
    std::set<u32> seen;
    for (int i = 0; i < 64; i++) seen.insert(made(40));
    CHECK(seen == (std::set<u32>{NPC_DEER, NPC_WOLF, NPC_RAIDER}));
    g_list_none = 100;
    CHECK(made(40) == 0);
    g_list_none = g_list_flags = 0;
    f32 p[3] = {0, 0, 0};
    u32 w = 0, c = 0, near[8];
    g_list_player_level = 12;
    const u32 wolf = osk_q_place(e.qs, 0xC00, REF_MARKER);
    CHECK(wolf && osk_quest_ref_position(e.qs, wolf, p, &w, &c) && osk_quest_actor_hostile(e.qs, wolf));
    const u32 n = osk_quest_dynamic_actors_near(e.qs, p, w, c, 500.f, near, 8);
    CHECK(n > 0);  // the app gets to see it
    osk_quest_sys_destroy(e.qs);
    osk_script_vm_destroy(e.vm);
}

// "x as Activator": the engine's types need no natives in their script to be known; a base form is no reference.
static void test_casts_to_base_types() {
    Env e;
    CHECK(setup(e));
    if (!e.qs) return;
    auto is = [&](u32 form, const char *cls) {
        const u32 id = osk_script_name(e.vm, cls);
        return id == OSK_SCR_NONE ? -1 : osk_quest_vm_form_is_a(&e.vmu, form, 0, id);
    };
    CHECK(is(REF_CHEST, "ObjectReference") > 0);
    CHECK(is(QUEST, "Quest") > 0 && is(QUEST, "ObjectReference") == 0);
    const u32 rows = e.qs->ref_used;
    CHECK(!osk_quest_vm_attach_on_demand(&e.vmu, e.vm, T7ACTI, 0)); // scripts of an activator run on its references
    CHECK(e.qs->ref_used == rows && !osk_q_ref(e.qs, T7ACTI, 0));
    osk_quest_sys_destroy(e.qs);
    osk_script_vm_destroy(e.vm);
}

// Issue #18: what a dragon's packages make it do in the air (Alduin over Helgen). It flies round a place without a stop, the
// radii and the height its package gives; it goes and hangs in the air, shouts, and goes on to the next place; it comes
// down on a marker on the ground to shout there; and it flies on when the package is over.
static f32 flat_ground_z;
static int flat_ground(void *, f32, f32, f32, u32, u32, f32 *z) { *z = flat_ground_z; return 1; }
static void test_issue18_dragon_flight() {
    enum : u32 {
        Q_AIR = 0x0008A001u, KW_DRAGON = 0x00035D59u, SHOUT = 0x0008A002u, MARKER = 0x00000034u, WCELL_D = 0x0008A00Fu,
        NPC_O = 0x0008A010u, NPC_S, NPC_L, NPC_P, REF_O = 0x0008A020u, REF_S, REF_L, REF_P, M_O = 0x0008A030u, M_1, M_2, M_L, M_T, M_A, M_B, M_B2, M_C, M_W1, M_W2,
        PK_O = 0x0008A040u, PK_S, PK_L, PK_P, PK_R, PK_W, NPC_R = 0x0008A050u, NPC_W, REF_R, REF_W,
        PK_H = 0x0008A060u, PK_F, FL_H, FL_F, NPC_H, REF_H, REF_F, M_H, M_F,
    };
    auto pkdt = [](u32 flags) { Bytes b = pod(flags); b.resize(12, 0); b[4] = 18; return b; };
    auto near = [](u32 form) { return cat({sub("ANAM", zs("Location")), sub("PLDT", cat({pod((s32)0), pod(form), pod((s32)50)}))}); };
    auto target = [](u32 form) { return cat({sub("ANAM", zs("SingleRef")), sub("PTDA", cat({pod((s32)0), pod(form), pod((s32)0)}))}); };
    auto number = [](f32 v) { return cat({sub("ANAM", zs("Float")), sub("CNAM", pod(v))}); };
    auto seq = [](u32 n) { return cat({sub("ANAM", zs("Sequence")), sub("CITC", pod((u32)0)), sub("PRCB", cat({pod(n), pod((u32)0)}))}); };
    auto proc = [](const char *name, std::vector<u8> in) {
        Bytes b = cat({sub("ANAM", zs("Procedure")), sub("CITC", pod((u32)0)), sub("PNAM", zs(name)), sub("FNAM", pod((u32)0))});
        for (u8 i : in) b = cat({b, sub("PKC2", pod(i))});
        return b;
    };
    auto pack = [&](u32 id, const char *edid, u32 flags, u32 inputs, Bytes in, Bytes tree) {
        return record("PACK", 0, id, cat({sub("EDID", zs(edid)), sub("PKDT", pkdt(flags)), sub("PSDT", [] { Bytes b(12, 0); b[0] = b[1] = b[2] = b[3] = (u8)-1; return b; }()),
                                          sub("PKCU", cat({pod(inputs), pod((u32)0), pod((u32)0)})), in, sub("XNAM", {}), tree}));
    };
    Bytes packs = group(label_tag("PACK"), 0, cat({
        pack(PK_O, "AirOrbit", 0, 4, cat({near(M_O), number(3000.f), number(5000.f), number(2000.f)}), cat({seq(1), proc("Orbit", {0, 1, 2, 3})})),
        pack(PK_S, "AirHoverShout", 0x100000u, 4, cat({near(M_1), near(M_2), target(M_T), number(0.f)}),
             cat({seq(4), proc("Hover", {0, 3}), proc("Shout", {2}), proc("Hover", {1, 3}), proc("Shout", {2})})),
        pack(PK_L, "AirLandShout", 0x100000u, 2, cat({near(M_L), target(M_T)}), cat({seq(2), proc("Travel", {0}), proc("Shout", {1})})),
        /* dunCGAlduinShoutStrafeTemplate: he flies in, breathes while he flies on, flies out */
        pack(PK_P, "AirFlyPast", 0x100000u, 4, cat({target(M_A), target(M_T), target(M_B), target(M_C)}),
             cat({seq(3), proc("Patrol", {0}), sub("ANAM", zs("Simultaneous")), sub("CITC", pod((u32)0)), sub("PRCB", cat({pod((u32)2), pod((u32)0)})),
                  proc("Shout", {1}), proc("Patrol", {2}), proc("Patrol", {3})})),
        /* ShoutFromOrbit (MQ306's dragons): round and round, a breath a round */
        pack(PK_R, "AirOrbitShout", 0x100000u, 5, cat({near(M_C), number(1000.f), number(1000.f), number(1000.f), target(M_C)}),
             cat({sub("ANAM", zs("Simultaneous")), sub("CITC", pod((u32)0)), sub("PRCB", cat({pod((u32)2), pod((u32)0)})), proc("Shout", {4}), proc("Orbit", {0, 1, 2, 3})})),
        /* TravelBackAndForthAndGuard (the road encounters): on foot, to and fro */
        pack(PK_W, "ToAndFroAndGuard", 0, 2, cat({near(M_W1), near(M_W2)}),
             cat({sub("ANAM", zs("Simultaneous")), sub("CITC", pod((u32)0)), sub("PRCB", cat({pod((u32)2), pod((u32)0)})), proc("Guard", {0}), seq(2),
                  proc("Travel", {0}), proc("Travel", {1})})),
        /* what two do while they fight (ECOR): one stays about his place, the other runs to the lever */
        pack(PK_H, "HoldTheTower", 0, 1, near(M_H), proc("HoldPosition", {0})), pack(PK_F, "RunToTheLever", 0, 1, near(M_F), proc("Travel", {0}))}));
    Bytes lists = group(label_tag("FLST"), 0, cat({record("FLST", 0, FL_H, cat({sub("EDID", zs("HoldList")), sub("LNAM", pod((u32)PK_H))})),
                                                    record("FLST", 0, FL_F, cat({sub("EDID", zs("RunList")), sub("LNAM", pod((u32)PK_F))}))}));
    auto npc = [](u32 id, const char *edid, u32 pk) {
        return record("NPC_", 0, id, cat({sub("EDID", zs(edid)), sub("FULL", zs(edid)), sub("KSIZ", pod((u32)1)), sub("KWDA", pod((u32)KW_DRAGON)), sub("PKID", pod(pk))}));
    };
    Bytes npcs = group(label_tag("NPC_"), 0, cat({npc(NPC_O, "DragonO", PK_O), npc(NPC_S, "DragonS", PK_S), npc(NPC_L, "DragonL", PK_L), npc(NPC_P, "DragonP", PK_P), npc(NPC_R, "DragonR", PK_R),
        record("NPC_", 0, NPC_W, cat({sub("EDID", zs("Walker")), sub("FULL", zs("Walker")), sub("PKID", pod((u32)PK_W))})),
        record("NPC_", 0, NPC_H, cat({sub("EDID", zs("Archer")), sub("FULL", zs("Archer")), sub("ECOR", pod((u32)FL_H))}))}));
    Bytes stat = group(label_tag("STAT"), 0, record("STAT", 0, MARKER, sub("EDID", zs("XMarkerHeading"))));
    auto alias = [](u32 id, const char *name, u32 ref, u32 pk) {
        return cat({sub("ALST", pod(id)), sub("ALID", zs(name)), sub("FNAM", pod((u32)0)), sub("ALFR", pod(ref)), sub("ALPC", pod(pk)), sub("ALED", {})});
    };
    Bytes qust = group(label_tag("QUST"), 0, record("QUST", 0, Q_AIR, cat({
        sub("EDID", zs("AirQuest")), sub("DNAM", cat({pod((u16)OSK_QUST_F_START_GAME_ENABLED), pod((u8)50), pod((u8)0), pod((u32)0), pod((u32)0)})),
        sub("INDX", cat({pod((u16)0), pod((u8)0), pod((u8)0)})), sub("QSDT", pod((u8)0)), sub("ANAM", pod((u32)7)),
        cat({sub("ALST", pod((u32)6)), sub("ALID", zs("F")), sub("FNAM", pod((u32)0)), sub("ALFR", pod((u32)REF_F)), sub("ECOR", pod((u32)FL_F)), sub("ALED", {})}),
        alias(0, "O", REF_O, PK_O), alias(1, "S", REF_S, PK_S), alias(2, "L", REF_L, PK_L), alias(3, "P", REF_P, PK_P), alias(4, "R", REF_R, PK_R), alias(5, "W", REF_W, PK_W)})));
    auto at = [](const char *type, u32 id, u32 b, f32 x, f32 y, f32 z) {
        return record(type, esm::REC_PERSISTENT, id, cat({sub("NAME", pod(b)), sub("DATA", floats({x, y, z, 0, 0, 0}))}));
    };
    Bytes refs = cat({at("ACHR", REF_O, NPC_O, 500.f, 0.f, 3000.f), at("ACHR", REF_S, NPC_S, 0.f, 6000.f, 3000.f), at("ACHR", REF_L, NPC_L, 0.f, -8000.f, 3000.f),
                      at("REFR", M_O, MARKER, 0.f, 0.f, 1000.f), at("REFR", M_1, MARKER, 0.f, 0.f, 1800.f), at("REFR", M_2, MARKER, 3000.f, 0.f, 1800.f),
                      at("REFR", M_L, MARKER, 2000.f, 2000.f, 30.f), at("REFR", M_T, MARKER, 4000.f, 4000.f, 0.f),
                      at("ACHR", REF_P, NPC_P, 9000.f, 12000.f, 1500.f), at("REFR", M_A, MARKER, 4000.f, 9000.f, 1200.f),
                      record("REFR", esm::REC_PERSISTENT, M_B, cat({sub("NAME", pod((u32)MARKER)), sub("XLKR", cat({pod((u32)0), pod((u32)M_B2)})),
                                                                    sub("DATA", floats({4000.f, 8500.f, 1000.f, 0, 0, 0}))})),
                      at("REFR", M_B2, MARKER, 4000.f, 1500.f, 1000.f), at("REFR", M_C, MARKER, 4000.f, -4000.f, 1200.f), at("ACHR", REF_R, NPC_R, 6000.f, -4000.f, 2000.f),
                      at("ACHR", REF_W, NPC_W, 300.f, 300.f, 0.f), at("REFR", M_W1, MARKER, 0.f, 0.f, 0.f), at("REFR", M_W2, MARKER, 800.f, 0.f, 0.f),
                      at("ACHR", REF_H, NPC_H, -300.f, 900.f, 0.f), at("ACHR", REF_F, NPC_H, -600.f, 900.f, 0.f), at("REFR", M_H, MARKER, -300.f, 1000.f, 0.f), at("REFR", M_F, MARKER, -600.f, 2000.f, 0.f)});
    Bytes pcell = record("CELL", esm::REC_PERSISTENT, WCELL_D, sub("DATA", pod((u16)0)));
    Bytes wgroup = group(label_tag("WRLD"), 0, cat({record("WRLD", 0, 0x3C, sub("EDID", zs("Tamriel"))),
        group(0x3C, esm::GRP_WORLD_CHILDREN, cat({pcell, group(WCELL_D, esm::GRP_CELL_CHILDREN, group(WCELL_D, esm::GRP_CELL_PERSISTENT, refs))}))}));
    esm::LoadOrder lo;
    std::string err;
    CHECK(lo.add_bytes("air.esm", cat({tes4(esm::REC_MASTER, {}), stat, npcs, lists, qust, packs, wgroup}), &err) && lo.build(&err));
    rec::Result rr;
    rec::Options ro;
    CHECK(rec::convert_records(lo, nullptr, ro, rr, &err));
    ai::Result ar;
    CHECK(ai::convert_ai(lo, ar, &err));
    script::Compiler comp;
    for (auto &o : std::vector<Obj>{base("Form", "", {}), base("ObjectReference", "Form", {}), base("Actor", "ObjectReference", {}), base("Quest", "Form", {})}) {
        pexb::Writer w;
        auto bytes = w.build(o);
        auto f = std::make_unique<pex::File>();
        CHECK(pex::parse(bytes.data(), bytes.size(), *f, &err));
        comp.add(std::move(f));
    }
    CHECK(comp.compile(&err));
    script::VmadStats vs;
    std::vector<u8> bind_blob = script::build_bindings(lo, comp, vs), index = comp.index_payload(), vm_mem(2u << 20), qs_mem;
    OskQuestVmUser vmu{};
    OskScriptConfig vc{};
    vc.mem = vm_mem.data(), vc.mem_size = vm_mem.size();
    vc.max_instances = 16, vc.max_stacks = 8, vc.max_strings = 256, vc.max_arrays = 8;
    vc.load_class = [](void *, u32, u64, u32 *) -> const void * { return nullptr; };
    vc.form_is_a = osk_quest_vm_form_is_a, vc.attach_on_demand = osk_quest_vm_attach_on_demand, vc.host_user = &vmu;
    OskScriptVM *vm = osk_script_vm_create(&vc, index.data(), (u32)index.size());
    CHECK(vm != nullptr);
    if (!vm) return;
    auto tab = [](const std::vector<world::Payload> &pl, const char *t) -> const void * {
        for (const auto &p : pl) if (p.key == rec::table_key(OSK_FOURCC(t[0], t[1], t[2], t[3]))) return p.bytes.data();
        return nullptr;
    };
    OskQuestConfig qc;
    osk_quest_default_config(&qc);
    qc.vm = vm, qc.bindings = bind_blob.data();
    qc.tables.qust = tab(rr.payloads, "QUST"), qc.tables.strp = tab(rr.payloads, "STRP"), qc.tables.refl = tab(rr.payloads, "REFL");
    qc.tables.fdir = tab(rr.payloads, "FDIR"), qc.tables.npc = tab(rr.payloads, "NPC_");
    qc.tables.pkai = tab(ar.payloads, "PKAI"), qc.tables.aicn = tab(ar.payloads, "AICN"), qc.tables.npkg = tab(ar.payloads, "NPKG");
    qc.tables.actv = tab(ar.payloads, "ACTV"), qc.tables.aist = tab(ar.payloads, "AIST"), qc.tables.qapk = tab(ar.payloads, "QAPK");
    qc.tables.npec = tab(ar.payloads, "NPEC"), qc.tables.qaec = tab(ar.payloads, "QAEC");
    qc.max_refs = 64, qc.max_values = 256;
    qs_mem.resize(osk_quest_sys_mem_size(&qc));
    qc.mem = qs_mem.data(), qc.mem_size = qs_mem.size();
    OskQuestSys *qs = osk_quest_sys_create(&qc);
    CHECK(qs != nullptr);
    if (!qs) { osk_script_vm_destroy(vm); return; }
    vmu.sys = qs;
    OskQuestWorldFns wf = {};
    wf.ground = flat_ground;
    flat_ground_z = 0.f;
    osk_quest_sys_set_world_fns(qs, &wf);
    osk_quest_sys_set_player(qs, (const f32[3]){0.f, 0.f, 0.f}, 0x3C, 0);
    if (!osk_quest_is_running(qs, Q_AIR)) osk_quest_start(qs, Q_AIR);
    const u32 who[6] = {REF_O, REF_S, REF_L, REF_P, REF_R, REF_W};
    const f32 dt = 1.f / 60.f;
    f32 was[6][3] = {}, slowest = 1e9f, fastest = 0.f, nearest = 1e9f, farthest = 0.f, round = 0.f, ang = 0.f, stood = 0.f, landed_z = 1e9f, hung = 0.f, longest = 0.f;
    u32 shouts[6] = {}, on_ground = 0, trips = 0, end = 0;
    f32 past_y = 0.f, past_v = 0.f, round_slowest = 1e9f;
    int began = 0, done_at = 0;
    f32 slow_done = 1e9f;
    for (int f = 0; f < 60 * 90; f++) {
        osk_quest_sys_update(qs, dt, 0);
        for (int k = 0; k < 6; k++) {
            OskQuestAiDirective d{};
            f32 p[3], rot[3];
            u32 w, c;
            if (!osk_quest_ai_directive(qs, who[k], &d) || !osk_quest_ref_moved(qs, who[k], p, rot, &w, &c)) continue;
            began |= 1 << k;
            const u32 had = shouts[k];
            shouts[k] = d.act_n;
            const f32 v = std::sqrt((p[0] - was[k][0]) * (p[0] - was[k][0]) + (p[1] - was[k][1]) * (p[1] - was[k][1]) + (p[2] - was[k][2]) * (p[2] - was[k][2])) / dt;
            if (k == 0 && f > 60 * 10) {  // round and round
                const f32 r = std::hypot(p[0], p[1]), a = std::atan2(p[0], p[1]);
                slowest = std::min(slowest, v), fastest = std::max(fastest, v), nearest = std::min(nearest, r), farthest = std::max(farthest, r);
                f32 da = a - ang;
                if (da > 3.14159f) da -= 6.28319f; else if (da < -3.14159f) da += 6.28319f;
                if (f > 60 * 10 + 1) round += da;
                ang = a;
                CHECK(d.fights == 1 && d.fly == OSK_QAI_FLY_FREE);
                if (g_fail) break;
            }
            if (k == 1 && f > 0) {
                CHECK(d.fights == 0);
                stood = v < 1.f ? stood + dt : 0.f;  // it may hang in the air for the length of a shout, not for good
                longest = std::max(longest, stood);
                if (d.done) done_at = done_at ? done_at : f;
                if (done_at && f > done_at + 180) slow_done = std::min(slow_done, v);
            }
            if (k == 2) {
                // somebody speaks with it on its way down: it lands all the same (Sahloknir hung in the air for the length of his line)
                if (d.fly == OSK_QAI_FLY_LANDS) osk_quest_set_talking(qs, REF_L);
                if (d.fly == OSK_QAI_FLY_SITS) {
                    osk_quest_set_talking(qs, 0);
                    on_ground++, landed_z = p[2], hung = std::hypot(p[0] - 2000.f, p[1] - 2000.f);
                    CHECK(d.perch == OSK_QAI_PERCH_GROUND);
                }
                if (d.act_n && !on_ground) CHECK(!"shouted before it was down");
            }
            if (k == 3 && shouts[k] > had) {  // in flight, ahead of what it shouts at
                past_y = p[1], past_v = v;
                CHECK(d.act_at == M_T && d.fly == OSK_QAI_FLY_FREE);
            }
            if (k == 4 && f > 60 * 10) round_slowest = std::min(round_slowest, v);
            if (k == 5) {
                const u32 at_end = std::hypot(p[0], p[1]) < 60.f ? 1u : std::hypot(p[0] - 800.f, p[1]) < 60.f ? 2u : 0u;
                if (at_end && at_end != end) trips++, end = at_end;
            }
            std::memcpy(was[k], p, sizeof p);
        }
        if (g_fail) break;
    }
    // on the ground in a fight, whatever its package does meanwhile (Odahviing in the trap, MQ301 150); in the air again once it is over
    osk_quest_actor_combat_state(qs, REF_O, OSK_PLAYER_REF, 1), osk_quest_dragon_grounded(qs, REF_O, 1);
    for (int f = 0; f < 30; f++) osk_quest_sys_update(qs, dt, 0);
    CHECK(osk_quest_flying_state(qs, REF_O) == 0);
    osk_quest_actor_combat_state(qs, REF_O, 0, 0);
    for (int f = 0; f < 30; f++) osk_quest_sys_update(qs, dt, 0);
    CHECK(osk_quest_flying_state(qs, REF_O) != 0);
    std::printf("issue #18: orbit %.0f..%.0f from its middle at %.0f..%.0f u/s, %.1f times round; %u shouts in the air, longest stop %.1f s; "
                "%u on the ground at %.0f\n", nearest, farthest, slowest, fastest, std::fabs(round) / 6.28319, (unsigned)shouts[1], longest, (unsigned)shouts[2], landed_z);
    std::printf("issue #18: fly-past: %u shout at y %.0f, %.0f u/s\n", (unsigned)shouts[3], past_y, past_v);
    CHECK(shouts[3] == 1 && past_y > 6000.f && past_y < 9500.f && past_v > 500.f);
    std::printf("issue #18: %u breaths on the round (never under %.0f u/s); the guard walked to an end of his way %u times\n", (unsigned)shouts[4], round_slowest, (unsigned)trips);
    CHECK(shouts[4] >= 10 && shouts[4] <= 30 && round_slowest > 1000.f);
    CHECK(trips >= 4);
    CHECK(began == 63);
    CHECK(slowest > 1000.f && fastest < 2300.f);
    CHECK(nearest > 2800.f && farthest < 5200.f);
    CHECK(std::fabs(round) > 6.28f * 4.f);
    CHECK(shouts[1] == 2 && longest < 5.f && done_at > 0 && slow_done > 500.f);
    CHECK(shouts[2] == 1 && on_ground > 60 && hung < 2.f && std::fabs(landed_z) < 1.f);
    /* Combat Override Package Lists: his own record's, and the one of his quest's role, which comes first */
    CHECK(osk_quest_fight_order(qs, REF_W, OSK_PLAYER_REF) == nullptr);
    const OskQuestFightOrder *h = osk_quest_fight_order(qs, REF_H, OSK_PLAYER_REF);
    CHECK(h && h->kind == OSK_QFO_HOLDS && h->package == PK_H && h->radius == 256.f && std::fabs(h->pos[0] + 300.f) < 1.f && std::fabs(h->pos[1] - 1000.f) < 1.f);
    const OskQuestFightOrder *g = nullptr;
    f32 at_lever = 1e9f;
    for (int f = 0; f < 60 * 20; f++) {
        g = osk_quest_fight_order(qs, REF_F, OSK_PLAYER_REF);
        osk_quest_sys_update(qs, dt, 0);
        f32 p[3], rot[3];
        u32 w, c;
        if (osk_quest_ref_moved(qs, REF_F, p, rot, &w, &c)) at_lever = std::hypot(p[0] + 600.f, p[1] - 2000.f);
    }
    std::printf("fight orders: at the lever within %.0f\n", at_lever);
    CHECK(g && g->kind == OSK_QFO_INSTEAD && g->package == PK_F && at_lever < 120.f);
    /* Somebody uses a dragon that lets itself be ridden (the keyword of its quest's role): only one on the ground takes them up;
     * then they are where it is, and no package moves them (Miraak on Apocrypha's summit). */
    osk_quest_activate(qs, REF_L, REF_W);
    osk_quest_sys_update(qs, dt, 0);
    OskQuestAiDirective rd{};
    CHECK(osk_quest_ai_directive(qs, REF_W, &rd) && rd.dragon == 0); /* (without the keyword it does not) */
    const u32 gifts[] = {Q_AIR, 0, OSK_QALX_KEYWORD, 0x0401BD7Du, Q_AIR, 2, OSK_QALX_KEYWORD, 0x0401BD7Du};
    osk_quest_alias_gifts(qs, gifts, 2);
    osk_quest_activate(qs, REF_O, REF_W); /* (another one, in the air) */
    osk_quest_sys_update(qs, dt, 0);
    CHECK(osk_quest_ai_directive(qs, REF_W, &rd) && rd.dragon == 0);
    osk_quest_activate(qs, REF_L, REF_W);
    for (int f = 0; f < 60 * 3; f++) osk_quest_sys_update(qs, dt, 0);
    f32 wp[3], lp[3], rr3[3];
    u32 rw, rc;
    CHECK(osk_quest_ai_directive(qs, REF_W, &rd) && rd.dragon == REF_L);
    CHECK(osk_quest_ref_moved(qs, REF_W, wp, rr3, &rw, &rc) && osk_quest_ref_moved(qs, REF_L, lp, rr3, &rw, &rc));
    CHECK(std::hypot(wp[0] - lp[0], wp[1] - lp[1]) < 60.f);
    /* A spell an alias gives goes when nobody fills it any more, also after a loaded game has told of every ability he has
     * (Survival Mode's lighter packs stayed after it was switched off). One a script gave stays. */
    const u32 spells[] = {Q_AIR, 0, OSK_QALX_SPELL, 0x0009A001u, Q_AIR, 0, OSK_QALX_SPELL, 0x0009A002u};
    osk_quest_alias_gifts(qs, spells, 2);
    const u32 slot = qs->qgift[0].slot, filled = qs->alias_fill[slot];
    osk_quest_add_spell(qs, OSK_PLAYER_REF, 0x0009A002u, 1);
    qs->alias_fill[slot] = OSK_PLAYER_REF, qs->alias_gen++;
    osk_quest_sys_update(qs, dt, 0);
    CHECK(osk_quest_has_spell(qs, OSK_PLAYER_REF, 0x0009A001u));
    for (u32 k = 0; k < 2; k++) osk_quest_player_ability_changed(qs, 0x0009A001u + k, 1);
    qs->alias_fill[slot] = filled == OSK_PLAYER_REF ? 0 : filled, qs->alias_gen++;
    osk_quest_sys_update(qs, dt, 0);
    CHECK(!osk_quest_has_spell(qs, OSK_PLAYER_REF, 0x0009A001u) && osk_quest_has_spell(qs, OSK_PLAYER_REF, 0x0009A002u));
    osk_quest_sys_destroy(qs);
    osk_script_vm_destroy(vm);
}

// The story manager's nodes: those that name one and the same place (parent, previous sibling) are all children, and one whose
// previous sibling hangs under another parent comes last. One of them was kept and the rest lost: 40 dungeon quests.
static void test_story_index(Env &e) {
    const u32 ROOT = 0x7001, A = 0x7002, B = 0x7003, C = 0x7004, D = 0x7005, OTHER = 0x7006, X = 0x7007;
    auto node = [](u32 parent, u32 prev) { OskRecSmnd r{}; r.parent = parent, r.prev = prev; return r; };
    std::vector<u8> t = oskr_table<OskRecSmnd>(OSK_FOURCC('S', 'M', 'N', 'D'), {{ROOT, node(0, 0)}, {A, node(ROOT, 0)}, {B, node(ROOT, 0)}, {C, node(ROOT, A)},
        {D, node(ROOT, X)}, {OTHER, node(0, 0)}, {X, node(OTHER, 0)}});
    OskQuestSys *qs = e.qs;
    const void *old = qs->t.smnd;
    s16 *first = qs->sm_first, *next = qs->sm_next;
    const auto start = qs->sm_quest_start;
    qs->t.smnd = t.data();
    std::vector<s16> mem(osk_q_story_index_size(&qs->t) / sizeof(s16) + 8);
    osk_q_story_index(qs, mem.data());
    u32 seen = 0, n = 0;
    s16 last = -1;
    for (s16 k = qs->sm_first[0]; k >= 0 && n < 16; k = qs->sm_next[k]) seen |= 1u << k, last = k, n++;
    CHECK(n == 4 && seen == (1u << 1 | 1u << 2 | 1u << 3 | 1u << 4) && last == 4); // A, C, B, and D without a true place at the end
    CHECK(qs->sm_first[5] == 6 && qs->sm_next[6] < 0);
    qs->t.smnd = old, qs->sm_first = first, qs->sm_next = next, qs->sm_quest_start = start;
}

// What a node asks, it asks about the player, not about the forge the thing was made at (Lost to the Ages: GetItemCount).
static void test_story_asks_the_player(Env &e) {
    const u32 ROOT = 0x7001, A = 0x7002, quest = QUEST;
    OskQuestSys *qs = e.qs;
    const void *old = qs->t.smnd;
    s16 *first = qs->sm_first, *next = qs->sm_next;
    const auto start = qs->sm_quest_start;
    osk_quest_stop(qs, quest);
    qs->qstate[osk_q_index(qs, quest)].flags = 0;
    OskRecSmnd ev{}, sq{};
    ev.type = OSK_SM_EVENT, ev.event = OSK_FOURCC('C', 'R', 'F', 'T');
    sq.type = OSK_SM_QUEST, sq.parent = ROOT, sq.cond = {0, 1}, sq.quests = {0, 1};
    std::vector<u8> t2 = oskr_table<OskRecSmnd>(OSK_FOURCC('S', 'M', 'N', 'D'), {{ROOT, ev}, {A, sq}});
    OskRecTableHeader h;
    std::memcpy(&h, t2.data(), sizeof h);
    std::memcpy(t2.data() + h.lists_offset, &quest, 4);
    OskRecCond c{};
    const OskRecCond *conds = qs->conds;
    const u32 ncond = qs->ncond;
    qs->t.smnd = t2.data(), qs->conds = &c, qs->ncond = 1;
    std::vector<s16> mem(osk_q_story_index_size(&qs->t) / sizeof(s16) + 8);
    osk_q_story_index(qs, mem.data());
    c.op = OSK_COND_EQ, c.func = OSK_CF_GET_IS_REFERENCE, c.value.f = 1.f, c.param1 = 0x9999;
    CHECK(osk_quest_story_craft(qs, 0x9999, 0x1234) == 0);
    c.param1 = OSK_PLAYER_REF;
    CHECK(osk_quest_story_craft(qs, 0x9999, 0x1234) == 1);
    osk_quest_stop(qs, quest);
    qs->conds = conds, qs->ncond = ncond;
    qs->t.smnd = old, qs->sm_first = first, qs->sm_next = next, qs->sm_quest_start = start;
}

int main() {
    Env e;
    if (!setup(e)) { std::printf("setup failed\n"); return 1; }
    test_tables(e);
    test_hostility(e);
    test_runtime(e);
    test_q3(e);
    test_q5_doors(e);
    test_q5_templates(e);
    test_story_index(e);
    test_levelled_hostility(e);
    test_levels(e);
    test_template_names(e);
    test_q5_words(e);
    test_q6(e);
    test_q7(e);
    test_q8(e);
    test_reserved(e);
    test_parity(e);
    test_mq101_triggers_and_scenes();
    test_issue10_greeters_and_world_acti();
    test_cart_ai_and_natives_fixes();
    test_ghidra_audit_quest_fixes();
    test_location_in_hold();
    test_location_without_list();
    test_reference_rows_reused();
    test_levelled_lists();
    test_casts_to_base_types();
    test_issue18_dragon_flight();
    test_q_completed_open_objective(e);
    test_story_asks_the_player(e);
    test_objective_rules(e); /* last: it restarts the quest and runs the clock on */
    test_player_enemy(e); /* (it loads a save) */
    if (g_fail) { std::printf("%d failure(s)\n", g_fail); return 1; }
    std::printf("quest tests ok\n");
    return 0;
}
