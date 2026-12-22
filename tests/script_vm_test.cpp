// Papyrus reader + compiler + VM tests on synthetic PEX bytes (owner S). No Bethesda data.
#include "script_pex_builder.h"

#include "oskc/pex.h"
#include "oskc/script_compile.h"
#include "script/script_vm.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <cstddef>
#include <memory>
#include <string>
#include <vector>

using namespace pexb;

static int g_fail = 0;
#define CHECK(c)                                                                 \
    do {                                                                         \
        if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); g_fail++; } \
    } while (0)

enum : u8 {
    IADD = 0x01, FADD = 0x02, IMUL = 0x05, IDIV = 0x07, FDIV = 0x08, NOT_ = 0x0A, CMP_LT = 0x10, CMP_GT = 0x12, CMP_GE = 0x13, ASSIGN = 0x0D, CAST = 0x0E, CMP_EQ = 0x0F, CMP_LE = 0x11,
    JMP = 0x14, JMPT = 0x15, JMPF = 0x16, CALLMETHOD = 0x17, CALLPARENT = 0x18, CALLSTATIC = 0x19, RET = 0x1A,
    STRCAT = 0x1B, PROPGET = 0x1C, PROPSET = 0x1D, ACREATE = 0x1E, ALEN = 0x1F, AGET = 0x20, ASET = 0x21, AFIND = 0x22
};

static Fn native_fn(const std::string &name, const std::string &ret, std::vector<std::pair<std::string, std::string>> params,
                    bool global) {
    Fn f;
    f.name = name;
    f.ret = ret;
    f.flags = (u8)(2 | (global ? 1 : 0));
    f.params = std::move(params);
    return f;
}
static Fn empty_fn(const std::string &name, std::vector<std::pair<std::string, std::string>> params = {}) {
    Fn f;
    f.name = name;
    f.params = std::move(params);
    return f;
}
static Ins report(V v) { return call(CALLSTATIC, {I("Test"), I("Report"), I("::NoneVar")}, {v}); }

static std::vector<Obj> make_scripts() {
    std::vector<Obj> v;
    {  // Form: engine base type, as in vanilla (GotoState/GetState are script functions over ::state)
        Obj o;
        o.name = "Form";
        State s;
        s.fns.push_back(native_fn("GetFormID", "Int", {}, false));
        s.fns.push_back(native_fn("RegisterForSingleUpdate", "None", {{"Float", "afInterval"}}, false));
        Fn gs;
        gs.name = "GotoState";
        gs.params = {{"String", "newState"}};
        gs.locals = {{"None", "::NoneVar"}};
        gs.code = {call(CALLMETHOD, {I("onEndState"), I("self"), I("::NoneVar")}, {}),
                   op(ASSIGN, {I("::state"), I("newState")}),
                   call(CALLMETHOD, {I("onBeginState"), I("self"), I("::NoneVar")}, {})};
        s.fns.push_back(gs);
        Fn get;
        get.name = "GetState";
        get.ret = "String";
        get.code = {op(RET, {I("::state")})};
        s.fns.push_back(get);
        for (const char *e : {"onBeginState", "onEndState", "OnInit", "OnUpdate"}) s.fns.push_back(empty_fn(e));
        s.fns.push_back(empty_fn("OnActivate", {{"ObjectReference", "akActionRef"}}));
        o.states.push_back(s);
        v.push_back(o);
    }
    {
        Obj o;
        o.name = "ObjectReference";
        o.parent = "Form";
        State s;
        s.fns.push_back(native_fn("Enable", "None", {{"Bool", "abFadeIn"}}, false));
        o.states.push_back(s);
        v.push_back(o);
    }
    {
        Obj o;
        o.name = "Utility";
        State s;
        s.fns.push_back(native_fn("Wait", "None", {{"Float", "afSeconds"}}, true));
        o.states.push_back(s);
        v.push_back(o);
    }
    {
        Obj o;
        o.name = "Game";
        State s;
        s.fns.push_back(native_fn("GetPlayer", "ObjectReference", {}, true));
        o.states.push_back(s);
        v.push_back(o);
    }
    {
        Obj o;
        o.name = "Test";
        State s;
        s.fns.push_back(native_fn("Report", "None", {{"Int", "v"}}, true));
        s.fns.push_back(native_fn("ReportS", "None", {{"String", "v"}}, true));
        o.states.push_back(s);
        v.push_back(o);
    }
    {  // TestScript extends ObjectReference
        Obj o;
        o.name = "TestScript";
        o.parent = "ObjectReference";
        o.auto_state = "idle";
        o.vars = {{"Int", "::Count_var", None()}, {"Int", "total", N(0)}, {"String", "msg", S("hello")}};
        Prop p;
        p.type = "Int";
        p.name = "Count";
        p.flags = 7;
        p.autovar = "::Count_var";
        o.props.push_back(p);
        State d;
        {
            Fn f;  // Add(a, b) = (a + b) * 2
            f.name = "Add";
            f.ret = "Int";
            f.params = {{"Int", "a"}, {"Int", "b"}};
            f.locals = {{"Int", "::temp0"}};
            f.code = {op(IADD, {I("::temp0"), I("a"), I("b")}), op(IMUL, {I("::temp0"), I("::temp0"), N(2)}),
                      op(RET, {I("::temp0")})};
            d.fns.push_back(f);
        }
        {
            Fn f;  // SumTo(n): loop
            f.name = "SumTo";
            f.ret = "Int";
            f.params = {{"Int", "n"}};
            f.locals = {{"Int", "i"}, {"Int", "s"}, {"Bool", "::t"}};
            f.code = {op(ASSIGN, {I("i"), N(1)}),          op(ASSIGN, {I("s"), N(0)}),
                      op(CMP_LE, {I("::t"), I("i"), I("n")}), op(JMPF, {I("::t"), N(4)}),
                      op(IADD, {I("s"), I("s"), I("i")}),     op(IADD, {I("i"), I("i"), N(1)}),
                      op(JMP, {N(-4)}),                       report(I("s")),
                      op(RET, {I("s")})};
            d.fns.push_back(f);
        }
        {
            Fn f;  // NoneNum: an unset value next to numbers (T-QUEST8)
            f.name = "NoneNum";
            f.locals = {{"Bool", "::b"}, {"Int", "::i"}};
            f.code = {op(CMP_EQ, {I("::b"), None(), N(0)}), op(CAST, {I("::i"), I("::b")}), report(I("::i")),
                      op(CMP_LE, {I("::b"), N(1), None()}), op(CAST, {I("::i"), I("::b")}), report(I("::i"))};
            d.fns.push_back(f);
        }
        {
            Fn f;  // CallAdd: script -> script call
            f.name = "CallAdd";
            f.locals = {{"Int", "::temp0"}};
            f.code = {call(CALLMETHOD, {I("Add"), I("self"), I("::temp0")}, {N(3), N(4)}), report(I("::temp0"))};
            d.fns.push_back(f);
        }
        {
            Fn f;  // parity: object comparisons are unordered, division by zero and INT_MIN / -1 do not trap
            f.name = "Cmps";
            f.locals = {{"Bool", "b"}, {"ObjectReference", "r1"}, {"ObjectReference", "r2"}, {"Int", "i"}, {"Float", "x"},
                        {"None", "::NoneVar"}};
            f.code = {call(CALLSTATIC, {I("Game"), I("GetPlayer"), I("r1")}, {}),
                      op(CMP_LT, {I("b"), I("r1"), I("r2")}), report(I("b")),
                      op(CMP_GT, {I("b"), I("r1"), I("r2")}), report(I("b")),
                      op(CMP_LE, {I("b"), I("r1"), I("r2")}), report(I("b")),
                      op(CMP_GE, {I("b"), I("r1"), I("r2")}), report(I("b")),
                      op(CMP_EQ, {I("b"), I("r1"), I("r2")}), report(I("b")),
                      op(CMP_LE, {I("b"), I("r2"), I("r2")}), report(I("b")), // None <= None: equal
                      op(FDIV, {I("x"), F(1.f), F(0.f)}), op(CAST, {I("i"), I("x")}), report(I("i")),
                      op(IDIV, {I("i"), N((s32)0x80000000), N(-1)}), report(I("i"))};
            d.fns.push_back(f);
        }
        {
            Fn f;
            f.name = "OnInit";
            f.code = {op(IADD, {I("total"), I("total"), N(100)})};
            d.fns.push_back(f);
        }
        {
            Fn f;  // arrays
            f.name = "Arrays";
            f.locals = {{"Int[]", "arr"}, {"Int", "t"}, {"Int", "idx"}, {"Int", "len"}, {"Int", "r"}};
            f.code = {op(ACREATE, {I("arr"), N(5)}),        op(ASET, {I("arr"), N(2), N(42)}),
                      op(AGET, {I("t"), I("arr"), N(2)}),   op(AFIND, {I("arr"), I("idx"), N(42), N(0)}),
                      op(ALEN, {I("len"), I("arr")}),       op(IMUL, {I("idx"), I("idx"), N(100)}),
                      op(IMUL, {I("len"), I("len"), N(1000)}), op(IADD, {I("r"), I("t"), I("idx")}),
                      op(IADD, {I("r"), I("r"), I("len")}), report(I("r"))};
            d.fns.push_back(f);
        }
        {
            Fn f;  // latent
            f.name = "Latent";
            f.code = {op(ASSIGN, {I("total"), N(1)}),
                      call(CALLSTATIC, {I("utility"), I("Wait"), I("::NoneVar")}, {F(1.0f)}),
                      op(ASSIGN, {I("total"), N(2)})};
            d.fns.push_back(f);
        }
        {
            Fn f;  // strings
            f.name = "Strs";
            f.locals = {{"String", "::s"}, {"Bool", "::b"}};
            f.code = {op(STRCAT, {I("::s"), S("a"), S("B")}), op(STRCAT, {I("::s"), I("::s"), N(7)}),
                      call(CALLSTATIC, {I("Test"), I("ReportS"), I("::NoneVar")}, {I("::s")}),
                      op(CMP_EQ, {I("::b"), I("::s"), S("AB7")}), op(CAST, {I("::temp_i"), I("::b")}),
                      report(I("::temp_i"))};
            f.locals.push_back({"Int", "::temp_i"});
            d.fns.push_back(f);
        }
        {
            Fn f;  // strcat of two values that both need converting (two temporary strings)
            f.name = "StrNums";
            f.locals = {{"String", "::s"}, {"Bool", "::b"}, {"Int", "::temp_i"}};
            f.code = {op(STRCAT, {I("::s"), N(7), N(8)}), op(CMP_EQ, {I("::b"), I("::s"), S("78")}),
                      op(CAST, {I("::temp_i"), I("::b")}), report(I("::temp_i"))};
            d.fns.push_back(f);
        }
        {
            Fn f;
            f.name = "OnUpdate";
            f.code = {op(IADD, {I("total"), I("total"), N(1000)})};
            d.fns.push_back(f);
        }
        {
            Fn f;
            f.name = "StartTimer";
            f.code = {call(CALLMETHOD, {I("RegisterForSingleUpdate"), I("self"), I("::NoneVar")}, {F(0.5f)})};
            d.fns.push_back(f);
        }
        {
            Fn f;  // natives: Game.GetPlayer() (test-bound) + Form.GetFormID (VM builtin)
            f.name = "PlayerId";
            f.locals = {{"ObjectReference", "::p"}, {"Int", "::id"}};
            f.code = {call(CALLSTATIC, {I("game"), I("GetPlayer"), I("::p")}, {}),
                      call(CALLMETHOD, {I("GetFormID"), I("::p"), I("::id")}, {}), report(I("::id")),
                      call(CALLMETHOD, {I("Enable"), I("::p"), I("::NoneVar")}, {B(true)})};
            d.fns.push_back(f);
        }
        {
            Fn f;  // property access through propget/propset + GetState
            f.name = "Props";
            f.locals = {{"Int", "::v"}, {"String", "::st"}};
            f.code = {op(PROPSET, {I("Count"), I("self"), N(9)}), op(PROPGET, {I("Count"), I("self"), I("::v")}),
                      report(I("::v")),
                      call(CALLMETHOD, {I("GetState"), I("self"), I("::st")}, {}),
                      call(CALLSTATIC, {I("Test"), I("ReportS"), I("::NoneVar")}, {I("::st")})};
            d.fns.push_back(f);
        }
        {
            Fn f;  // a declared local that is never assigned used as receiver (PF_dunCGAlduinCShoutStrafe01P's defect)
            f.name = "Defect";
            f.locals = {{"Int", "::temp0"}, {"TestScript", "myQuest"}};
            f.code = {op(ASSIGN, {I("::temp0"), N(1)}), op(PROPSET, {I("Count"), I("myQuest"), I("::temp0")}),
                      report(N(5))};
            d.fns.push_back(f);
        }
        o.states.push_back(d);
        State idle;
        idle.name = "idle";
        {
            Fn f;
            f.name = "OnActivate";
            f.params = {{"ObjectReference", "akActionRef"}};
            f.code = {op(IADD, {I("::Count_var"), I("::Count_var"), N(1)}),
                      call(CALLMETHOD, {I("GotoState"), I("self"), I("::NoneVar")}, {S("busy")})};
            idle.fns.push_back(f);
            Fn e;
            e.name = "onEndState";
            e.code = {op(IADD, {I("total"), I("total"), N(10)})};
            idle.fns.push_back(e);
        }
        o.states.push_back(idle);
        State busy;
        busy.name = "Busy";
        {
            Fn f;
            f.name = "OnActivate";
            f.params = {{"ObjectReference", "akActionRef"}};
            f.code = {op(IADD, {I("::Count_var"), I("::Count_var"), N(100)})};
            busy.fns.push_back(f);
            Fn b;
            b.name = "onBeginState";
            b.code = {op(IADD, {I("total"), I("total"), N(20)})};
            busy.fns.push_back(b);
        }
        o.states.push_back(busy);
        v.push_back(o);
    }
    {  // ChildScript: callparent + direct write of the parent's auto-property backing variable
        Obj o;
        o.name = "ChildScript";
        o.parent = "TestScript";
        o.vars = {{"Int", "limit_v", N(0)}, {"Int", "slow_v", N(0)}, {"Int", "sets", N(0)}};
        Prop lim;  // a full property: its Set keeps 1..100 and turns anything else into 1 (TrapTriggerBase.TriggerCount)
        lim.type = "Int", lim.name = "Limit", lim.flags = 3;
        lim.get.ret = "Int";
        lim.get.code = {op(RET, {I("limit_v")})};
        lim.set.params = {{"Int", "value"}};
        lim.set.locals = {{"Bool", "::b"}};
        lim.set.code = {op(IADD, {I("sets"), I("sets"), N(1)}), op(CMP_LE, {I("::b"), I("value"), N(100)}), op(JMPF, {I("::b"), N(3)}),
                        op(ASSIGN, {I("limit_v"), I("value")}), op(JMP, {N(2)}), op(ASSIGN, {I("limit_v"), N(1)})};
        o.props.push_back(lim);
        Prop slow = lim;  // ... and one whose Set waits
        slow.name = "Slow";
        slow.get.code = {op(RET, {I("slow_v")})};
        slow.set.locals = {};
        slow.set.code = {call(CALLSTATIC, {I("utility"), I("Wait"), I("::NoneVar")}, {F(1.0f)}), op(ASSIGN, {I("slow_v"), I("value")})};
        o.props.push_back(slow);
        State d;
        Fn f;
        f.name = "Add";
        f.ret = "Int";
        f.params = {{"Int", "a"}, {"Int", "b"}};
        f.locals = {{"Int", "::temp0"}};
        f.code = {call(CALLPARENT, {I("Add"), I("::temp0")}, {I("a"), I("b")}), op(IADD, {I("::temp0"), I("::temp0"), N(1)}),
                  op(RET, {I("::temp0")})};
        d.fns.push_back(f);
        Fn bump;
        bump.name = "Bump";
        bump.code = {op(IADD, {I("::Count_var"), I("::Count_var"), N(7)})};
        d.fns.push_back(bump);
        Fn lazy;  // T-P4: static call into a class nothing else loads (async class test)
        lazy.name = "CallLazy";
        lazy.locals = {{"Int", "::temp0"}};
        lazy.code = {call(CALLSTATIC, {I("LazyScript"), I("Twice"), I("::temp0")}, {N(21)}), report(I("::temp0"))};
        d.fns.push_back(lazy);
        Fn trap;  // the longest vanilla event: ten arguments of every kind
        trap.name = "OnTrapHit";
        trap.params = {{"ObjectReference", "akTarget"}, {"Float", "afXVel"}, {"Float", "afYVel"}, {"Float", "afZVel"}, {"Float", "afXPos"},
                       {"Float", "afYPos"}, {"Float", "afZPos"}, {"Int", "aeMaterial"}, {"Bool", "abInitialHit"}, {"Int", "aeMotionType"}};
        for (const auto &p : trap.params) trap.code.push_back(report(I(p.second.c_str())));
        d.fns.push_back(trap);
        Fn full;  // as many as the queue holds
        full.name = "OnFull";
        for (int i = 0; i < OSK_SCRIPT_MAX_EVENT_ARGS; i++) {
            full.params.push_back({"Int", "p" + std::to_string(i)});
            full.code.push_back(report(I(full.params.back().second.c_str())));
        }
        d.fns.push_back(full);
        o.states.push_back(d);
        v.push_back(o);
    }
    {  // NoneScript: where a None came from (the data, or a script that cleared the value)
        Obj o;
        o.name = "NoneScript";
        o.parent = "ObjectReference";
        for (const char *n : {"Unset", "Filled"}) {
            const std::string var = std::string("::") + n + "_var";
            o.vars.push_back({"TestScript", var, None()});
            Prop p;
            p.type = "TestScript", p.name = n, p.flags = 7, p.autovar = var;
            o.props.push_back(p);
        }
        State d;
        auto use = [](const char *name, const char *var) {
            Fn f;
            f.name = name;
            f.locals = {{"Int", "::i"}};
            f.code = {op(PROPGET, {I("Count"), I(var), I("::i")})};
            return f;
        };
        d.fns.push_back(use("UseUnset", "::Unset_var"));
        d.fns.push_back(use("UseFilled", "::Filled_var"));
        Fn clear;  // a function of the class writes it: None may be the engine's fault
        clear.name = "Clear";
        clear.code = {op(ASSIGN, {I("::Filled_var"), None()})};
        d.fns.push_back(clear);
        Fn cast;  // a cast to a script the object does not have
        cast.name = "UseCast";
        cast.params = {{"ObjectReference", "ref"}};
        cast.locals = {{"TestScript", "::t"}, {"Int", "::i"}};
        cast.code = {op(CAST, {I("::t"), I("ref")}), op(PROPGET, {I("Count"), I("::t"), I("::i")})};
        d.fns.push_back(cast);
        Fn say;
        say.name = "Say";
        say.params = {{"Int", "n"}};
        say.code = {report(I("n"))};
        d.fns.push_back(say);
        o.states.push_back(d);
        v.push_back(o);
    }
    {
        Obj o;
        o.name = "LazyScript";
        State d;
        Fn f;
        f.name = "Twice";
        f.ret = "Int";
        f.flags = 1;  // global
        f.params = {{"Int", "a"}};
        f.locals = {{"Int", "::temp0"}};
        f.code = {op(IADD, {I("::temp0"), I("a"), I("a")}), op(RET, {I("::temp0")})};
        d.fns.push_back(f);
        o.states.push_back(d);
        v.push_back(o);
    }
    {  // a puzzle's part: its load event takes a while and puts it into the state where it can be used
        Obj o;
        o.name = "LoadsScript";
        o.parent = "TestScript";
        State d;
        Fn f;
        f.name = "OnLoad";
        f.code = {call(CALLSTATIC, {I("utility"), I("Wait"), I("::NoneVar")}, {F(1.0f)}),
                  call(CALLMETHOD, {I("GotoState"), I("self"), I("::NoneVar")}, {S("ready")})};
        d.fns.push_back(f);
        o.states.push_back(d);
        State ready;
        ready.name = "ready";
        Fn use;
        use.name = "OnActivate";
        use.params = {{"ObjectReference", "akActionRef"}};
        use.code = {report(N(7))};
        ready.fns.push_back(use);
        o.states.push_back(ready);
        v.push_back(o);
    }
    return v;
}

struct Env {
    script::Compiler comp;
    std::vector<u8> index;
    std::map<u32, const script::ClassInfo *> by_id;
    std::vector<u8> mem;
    OskScriptVM *vm = nullptr;
    std::vector<s32> reports;
    std::vector<std::string> sreports;
};

static const void *loader(void *user, u32 name, u64, u32 *size) {
    Env *e = (Env *)user;
    auto it = e->by_id.find(name);
    if (it == e->by_id.end()) return nullptr;
    *size = (u32)it->second->payload.size();
    return it->second->payload.data();
}
static int n_report(OskScriptCall *c, void *u) {
    ((Env *)u)->reports.push_back(c->argc ? c->args[0].v.i : -999);
    return OSK_SCRIPT_DONE;
}
static int n_reports(OskScriptCall *c, void *u) {
    ((Env *)u)->sreports.push_back(c->argc ? osk_script_string_get(c->vm, c->args[0]) : "");
    return OSK_SCRIPT_DONE;
}
static int n_player(OskScriptCall *c, void *) {
    c->ret = osk_script_obj(0x14, 0);
    return OSK_SCRIPT_DONE;
}
static int g_enable_calls = 0;
static int n_enable(OskScriptCall *c, void *) {
    g_enable_calls += (c->self.v.u == 0x14 && c->argc == 1 && c->args[0].v.i == 1);
    return OSK_SCRIPT_DONE;
}

static void test_reader() {
    auto objs = make_scripts();
    Writer w;
    auto bytes = w.build(objs[5]);
    pex::File f;
    std::string err;
    CHECK(pex::parse(bytes.data(), bytes.size(), f, &err));
    CHECK(f.major == 3 && f.game_id == 1);
    CHECK(f.objects.size() == 1);
    CHECK(f.str(f.objects[0].name) == "TestScript");
    CHECK(f.objects[0].vars.size() == 3 && f.objects[0].props.size() == 1 && f.objects[0].props[0].is_auto());
    CHECK(f.objects[0].states.size() == 3);
    // truncated / corrupted inputs fail cleanly
    CHECK(!pex::parse(bytes.data(), bytes.size() - 3, f, &err));
    auto bad = bytes;
    bad[0] = 0;
    CHECK(!pex::parse(bad.data(), bad.size(), f, &err));
}

// T-P4 async classes: the test loader "streams" a class until the test lets the requested ones arrive.
static std::set<u32> g_arrived, g_requested;
static int class_req(void *, u32 name, u64) {
    if (g_arrived.count(name)) return 1;
    g_requested.insert(name);
    return 0;
}
static size_t arrive() {
    size_t n = g_requested.size();
    g_arrived.insert(g_requested.begin(), g_requested.end());
    g_requested.clear();
    return n;
}

static bool setup(Env &e, size_t mem = 4 << 20, bool async = false) {
    for (auto &o : make_scripts()) {
        Writer w;
        auto bytes = w.build(o);
        auto f = std::make_unique<pex::File>();
        std::string err;
        if (!pex::parse(bytes.data(), bytes.size(), *f, &err)) { std::printf("parse %s: %s\n", o.name.c_str(), err.c_str()); return false; }
        e.comp.add(std::move(f));
    }
    std::string err;
    if (!e.comp.compile(&err)) { std::printf("compile: %s\n", err.c_str()); return false; }
    for (auto *c : e.comp.classes()) e.by_id[c->name_id] = c;
    e.index = e.comp.index_payload();
    e.mem.resize(mem);
    OskScriptConfig cfg{};
    cfg.mem = e.mem.data();
    cfg.mem_size = e.mem.size();
    cfg.max_instances = 64;
    cfg.max_stacks = 8;
    cfg.max_strings = 256;
    cfg.max_arrays = 16;
    cfg.load_class = loader;
    cfg.loader_user = &e;
    if (async) cfg.class_request = class_req;
    e.vm = osk_script_vm_create(&cfg, e.index.data(), (u32)e.index.size());
    if (!e.vm) return false;
    osk_script_bind_native(e.vm, "Test", "Report", n_report, &e);
    osk_script_bind_native(e.vm, "Test", "ReportS", n_reports, &e);
    osk_script_bind_native(e.vm, "Game", "GetPlayer", n_player, nullptr);
    osk_script_bind_native(e.vm, "ObjectReference", "Enable", n_enable, nullptr);
    return true;
}

static u32 nm(Env &e, const char *s) { return osk_script_name(e.vm, s); }
static s32 var_i(Env &e, OskScriptInst in, const char *v) {
    OskScriptValue x{};
    if (osk_script_instance_get_var(e.vm, in, nm(e, v), &x)) return -12345;
    return x.v.i;
}

static void test_compiler(Env &e) {
    const auto &s = e.comp.stats();
    CHECK(s.failed == 0);
    // Game.GetPlayer / Utility.Wait / Test.Report / GetFormID / Enable resolve to native calls at convert time
    CHECK(s.calls_native >= 8);
    // GotoState/onEndState/Add stay dynamic
    CHECK(s.calls_dynamic >= 3);
    CHECK(osk_script_native_find(e.vm, "objectreference", "ENABLE") != OSK_SCR_NONE);
    CHECK(osk_script_native_find(e.vm, "Form", "Nope") == OSK_SCR_NONE);
}

static void test_vm(Env &e) {
    OskScriptInst in = osk_script_instance_create(e.vm, 0x1000, 0, nm(e, "TestScript"));
    CHECK(in != 0);
    CHECK(osk_script_instance_state(e.vm, in) == nm(e, "idle"));
    CHECK(var_i(e, in, "total") == 0);
    OskScriptValue msg{};
    CHECK(osk_script_instance_get_var(e.vm, in, nm(e, "msg"), &msg) == OSK_OK);
    CHECK(std::strcmp(osk_script_string_get(e.vm, msg), "hello") == 0);

    // events: OnInit
    CHECK(osk_script_send_event(e.vm, osk_script_obj(0x1000, 0), nm(e, "OnInit"), nullptr, 0) == OSK_OK);
    osk_script_run(e.vm, 0, 0, 0);
    CHECK(var_i(e, in, "total") == 100);

    // arithmetic + calls + branching
    e.reports.clear();
    osk_script_call(e.vm, in, nm(e, "CallAdd"), nullptr, 0);
    OskScriptValue a = osk_script_int(10);
    osk_script_call(e.vm, in, nm(e, "SumTo"), &a, 1);
    osk_script_call(e.vm, in, nm(e, "Arrays"), nullptr, 0);
    osk_script_run(e.vm, 0, 0, 0);
    CHECK(e.reports.size() == 3);
    if (e.reports.size() == 3) {
        CHECK(e.reports[0] == 14);
        CHECK(e.reports[1] == 55);
        CHECK(e.reports[2] == 42 + 200 + 5000);
    }

    // states: idle.OnActivate -> count 1, GotoState("busy") -> idle.onEndState (+10), busy.onBeginState (+20)
    OskScriptValue actor = osk_script_obj(0x14, 0);
    osk_script_send_event(e.vm, osk_script_obj(0x1000, 0), nm(e, "OnActivate"), &actor, 1);
    osk_script_run(e.vm, 0, 0, 0);
    CHECK(var_i(e, in, "::count_var") == 1);
    CHECK(var_i(e, in, "total") == 130);
    CHECK(osk_script_instance_state(e.vm, in) == nm(e, "busy"));
    osk_script_send_event(e.vm, osk_script_obj(0x1000, 0), nm(e, "OnActivate"), &actor, 1);
    osk_script_run(e.vm, 0, 0, 0);
    CHECK(var_i(e, in, "::count_var") == 101);

    // properties + GetState through ::state
    e.reports.clear();
    e.sreports.clear();
    osk_script_call(e.vm, in, nm(e, "Props"), nullptr, 0);
    osk_script_run(e.vm, 0, 0, 0);
    CHECK(e.reports.size() == 1 && e.reports[0] == 9);
    CHECK(e.sreports.size() == 1 && e.sreports[0] == "busy");

    // strings
    e.reports.clear();
    e.sreports.clear();
    osk_script_call(e.vm, in, nm(e, "Strs"), nullptr, 0);
    osk_script_run(e.vm, 0, 0, 0);
    CHECK(e.sreports.size() == 1 && e.sreports[0] == "aB7");
    CHECK(e.reports.size() == 1 && e.reports[0] == 1);  // case-insensitive ==

    // natives: bound Game.GetPlayer + builtin GetFormID + bound Enable
    e.reports.clear();
    osk_script_call(e.vm, in, nm(e, "PlayerId"), nullptr, 0);
    osk_script_run(e.vm, 0, 0, 0);
    CHECK(e.reports.size() == 1 && e.reports[0] == 0x14);
    CHECK(g_enable_calls == 1);

    // latent Utility.Wait(1.0)
    u32 sid = osk_script_call(e.vm, in, nm(e, "Latent"), nullptr, 0);
    osk_script_run(e.vm, 0, 0, 0);
    CHECK(var_i(e, in, "total") == 1);
    CHECK(osk_script_stack_alive(e.vm, sid));
    osk_script_run(e.vm, 0.5f, 0, 0);
    CHECK(var_i(e, in, "total") == 1);
    osk_script_run(e.vm, 0.6f, 0, 0);
    CHECK(var_i(e, in, "total") == 2);
    CHECK(!osk_script_stack_alive(e.vm, sid));

    // RegisterForSingleUpdate -> OnUpdate once
    osk_script_call(e.vm, in, nm(e, "StartTimer"), nullptr, 0);
    osk_script_run(e.vm, 0, 0, 0);
    osk_script_run(e.vm, 0.4f, 0, 0);
    CHECK(var_i(e, in, "total") == 2);
    osk_script_run(e.vm, 0.2f, 0, 0);
    CHECK(var_i(e, in, "total") == 1002);
    osk_script_run(e.vm, 1.0f, 0, 0);
    CHECK(var_i(e, in, "total") == 1002);

    // inheritance: callparent + parent var write
    OskScriptInst ch = osk_script_instance_create(e.vm, 0x2000, 0, nm(e, "ChildScript"));
    CHECK(ch != 0);
    CHECK(osk_script_instance_state(e.vm, ch) == nm(e, "idle"));  // inherited auto state
    e.reports.clear();
    osk_script_call(e.vm, ch, nm(e, "CallAdd"), nullptr, 0);  // TestScript.CallAdd -> dynamic Add -> ChildScript.Add
    osk_script_call(e.vm, ch, nm(e, "Bump"), nullptr, 0);
    osk_script_run(e.vm, 0, 0, 0);
    CHECK(e.reports.size() == 1 && e.reports[0] == 15);
    CHECK(var_i(e, ch, "::count_var") == 7);

    // instruction budget: SumTo(1000) needs > 100 instructions; it is resumed on the next run
    e.reports.clear();
    a = osk_script_int(1000);
    osk_script_call(e.vm, in, nm(e, "SumTo"), &a, 1);
    u64 n1 = osk_script_run(e.vm, 0, 0, 100);
    CHECK(n1 == 100 && e.reports.empty());
    osk_script_run(e.vm, 0, 0, 0);
    CHECK(e.reports.size() == 1 && e.reports[0] == 500500);

    // persistence round trip (instances, vars incl. strings, state, pending timer)
    osk_script_call(e.vm, in, nm(e, "StartTimer"), nullptr, 0);
    osk_script_run(e.vm, 0, 0, 0);
    std::vector<u8> save(64 * 1024);
    u32 n = osk_script_save(e.vm, save.data(), (u32)save.size());
    CHECK(n > 0);
    Env e2;
    CHECK(setup(e2));
    CHECK(osk_script_load(e2.vm, save.data(), n) == OSK_OK);
    OskScriptInst in2 = osk_script_instance_find(e2.vm, 0x1000, 0, osk_script_name(e2.vm, "TestScript"));
    CHECK(in2 != 0);
    CHECK(var_i(e2, in2, "total") == 1002);
    CHECK(var_i(e2, in2, "::count_var") == 9);
    CHECK(osk_script_instance_state(e2.vm, in2) == osk_script_name(e2.vm, "busy"));
    OskScriptValue m2{};
    osk_script_instance_get_var(e2.vm, in2, osk_script_name(e2.vm, "msg"), &m2);
    CHECK(std::strcmp(osk_script_string_get(e2.vm, m2), "hello") == 0);
    osk_script_run(e2.vm, 0.6f, 0, 0);  // restored timer fires OnUpdate
    CHECK(var_i(e2, in2, "total") == 2002);

    // the original script's own None defect: the function goes on, counted apart from engine errors
    e.reports.clear();
    osk_script_call(e.vm, in, nm(e, "Defect"), nullptr, 0);
    osk_script_run(e.vm, 0, 0, 0);
    CHECK(e.reports.size() == 1 && e.reports[0] == 5);

    OskScriptStats st;
    osk_script_stats(e.vm, &st);
    CHECK(st.errors == 0);
    CHECK(st.script_defects == 1);
    std::printf("vm: %llu instructions, %llu native calls, %u classes loaded, heap %zu B\n",
                (unsigned long long)st.instructions, (unsigned long long)st.native_calls, st.classes_loaded, st.heap_used);
}

// T-QUEST8: with a frame budget a thread that loops goes on in the next run (so a polling loop costs a bounded share of
// each frame); None is 0 next to a number; an event only for handlers of the current state.
static void test_q8(Env &e) {
    OskScriptInst in = osk_script_instance_find(e.vm, 0x1000, 0, nm(e, "TestScript"));
    CHECK(in != 0);
    e.reports.clear();
    OskScriptStats s0, s1;
    osk_script_stats(e.vm, &s0);
    OskScriptValue a = osk_script_int(300);
    osk_script_call(e.vm, in, nm(e, "SumTo"), &a, 1);
    osk_script_run(e.vm, 0, 1000000, 0);
    CHECK(e.reports.empty());
    int runs = 1;
    for (; runs < 50 && e.reports.empty(); runs++) osk_script_run(e.vm, 0, 1000000, 0);
    osk_script_stats(e.vm, &s1);
    CHECK(e.reports.size() == 1 && e.reports[0] == 45150 && runs >= 4 && runs <= 6);
    CHECK(s1.loop_yields - s0.loop_yields == 4);
    e.reports.clear();
    osk_script_call(e.vm, in, nm(e, "NoneNum"), nullptr, 0);
    osk_script_run(e.vm, 0, 0, 0);
    CHECK(e.reports.size() == 2 && e.reports[0] == 1 && e.reports[1] == 0);
    osk_script_stats(e.vm, &s0);
    osk_script_send_event_handled(e.vm, osk_script_obj(0x1000, 0), nm(e, "OnActivate"), nullptr, 0); // Form's is empty
    osk_script_stats(e.vm, &s1);
    CHECK(s1.events_dispatched == s0.events_dispatched);
    const s32 t0 = var_i(e, in, "total");
    osk_script_send_event_handled(e.vm, osk_script_obj(0x1000, 0), nm(e, "OnInit"), nullptr, 0);
    osk_script_run(e.vm, 0, 0, 0);
    CHECK(var_i(e, in, "total") != t0 || t0 == 100);
}

static void test_gc(Env &e) {
    // Many strcats on a tiny string table must recycle dynamic strings.
    OskScriptInst in = osk_script_instance_find(e.vm, 0x1000, 0, nm(e, "TestScript"));
    e.sreports.clear();
    for (int i = 0; i < 400; i++) {
        osk_script_call(e.vm, in, nm(e, "Strs"), nullptr, 0);
        osk_script_run(e.vm, 0, 0, 0);
    }
    OskScriptStats st;
    osk_script_stats(e.vm, &st);
    CHECK(e.sreports.size() == 400);
    CHECK(st.gc_runs > 0);
    bool all = true;
    for (auto &s : e.sreports) all = all && s == "aB7";
    CHECK(all);
    // STRCAT whose operands both convert: when the table fills up while converting the second operand, the GC runs
    // and must not free (or hand out again) the first operand's text before it is copied
    e.reports.clear();
    u32 gc0 = st.gc_runs;
    for (int i = 0; i < 600; i++) {
        osk_script_call(e.vm, in, nm(e, "StrNums"), nullptr, 0);
        osk_script_run(e.vm, 0, 0, 0);
    }
    osk_script_stats(e.vm, &st);
    CHECK(e.reports.size() == 600);
    CHECK(st.gc_runs > gc0);
    all = true;
    for (s32 r : e.reports) all = all && r == 1;
    CHECK(all);
}


// Q3: running threads survive save/load (STK2): a thread inside a latent Utility.Wait and a thread paused mid-function
// by the instruction budget resume where they were. osk_script_reset drops every instance/thread/timer but keeps
// the classes and natives.
static void test_threads(Env &e) {
    OskScriptInst in = osk_script_instance_find(e.vm, 0x1000, 0, nm(e, "TestScript"));
    CHECK(in != 0);
    osk_script_call(e.vm, in, nm(e, "Latent"), nullptr, 0);
    osk_script_run(e.vm, 0, 0, 0);
    CHECK(var_i(e, in, "total") == 1);
    e.reports.clear();
    OskScriptValue a = osk_script_int(1000);
    osk_script_call(e.vm, in, nm(e, "SumTo"), &a, 1);
    CHECK(osk_script_run(e.vm, 0, 0, 100) == 100 && e.reports.empty());  // paused mid-loop
    std::vector<u8> save(64 * 1024);
    u32 n = osk_script_save(e.vm, save.data(), (u32)save.size());
    CHECK(n > 0);
    Env e3;
    CHECK(setup(e3));
    CHECK(osk_script_load(e3.vm, save.data(), n) == OSK_OK);
    OskScriptStats st;
    osk_script_stats(e3.vm, &st);
    CHECK(st.stacks_restored == 2 && st.stacks_dropped_on_load == 0 && st.stacks_live == 2);
    // the saved VM saves to the same bytes
    std::vector<u8> save2(64 * 1024);
    u32 n2 = osk_script_save(e3.vm, save2.data(), (u32)save2.size());
    CHECK(n2 == n && std::memcmp(save.data(), save2.data(), n) == 0);
    OskScriptInst in3 = osk_script_instance_find(e3.vm, 0x1000, 0, osk_script_name(e3.vm, "TestScript"));
    CHECK(in3 != 0);
    osk_script_run(e3.vm, 0, 0, 0);
    CHECK(e3.reports.size() == 1 && e3.reports[0] == 500500);  // the loop finished with its saved registers
    CHECK(var_i(e3, in3, "total") == 1);
    // the save also holds the OnUpdate timer registered by test_vm (0.5 s left): it fires first, then the wait ends
    osk_script_run(e3.vm, 0.7f, 0, 0);
    CHECK(var_i(e3, in3, "total") == 1001);
    osk_script_run(e3.vm, 0.4f, 0, 0);
    CHECK(var_i(e3, in3, "total") == 2);
    osk_script_stats(e3.vm, &st);
    CHECK(st.stacks_live == 0 && st.errors == 0);
    // finish the original too
    osk_script_run(e.vm, 1.1f, 0, 0);

    // reset: nothing survives, classes stay usable
    osk_script_call(e3.vm, in3, nm(e3, "Latent"), nullptr, 0);
    osk_script_call(e3.vm, in3, nm(e3, "StartTimer"), nullptr, 0);
    osk_script_run(e3.vm, 0, 0, 0);
    osk_script_reset(e3.vm);
    osk_script_stats(e3.vm, &st);
    CHECK(st.instances == 0 && st.stacks_live == 0);
    CHECK(osk_script_instance_find(e3.vm, 0x1000, 0, osk_script_name(e3.vm, "TestScript")) == 0);
    osk_script_run(e3.vm, 2.f, 0, 0);  // no timer fires, no thread resumes
    osk_script_stats(e3.vm, &st);
    CHECK(st.errors == 0 && st.instances == 0);
    OskScriptInst fresh = osk_script_instance_create(e3.vm, 0x1000, 0, osk_script_name(e3.vm, "TestScript"));
    CHECK(fresh != 0 && var_i(e3, fresh, "total") == 0);
    e3.reports.clear();
    a = osk_script_int(10);
    osk_script_call(e3.vm, fresh, nm(e3, "SumTo"), &a, 1);
    osk_script_run(e3.vm, 0, 0, 0);
    CHECK(e3.reports.size() == 1 && e3.reports[0] == 55);
}

static void test_parity(Env &e) {
    OskScriptInst in = osk_script_instance_find(e.vm, 0x1000, 0, nm(e, "TestScript"));
    CHECK(in != 0);
    e.reports.clear();
    osk_script_call(e.vm, in, nm(e, "Cmps"), nullptr, 0);
    osk_script_run(e.vm, 0, 0, 0);
    CHECK(e.reports.size() == 8);
    if (e.reports.size() == 8) {
        CHECK(e.reports[0] == 0 && e.reports[1] == 0 && e.reports[2] == 0 && e.reports[3] == 0); // player vs None: unordered
        CHECK(e.reports[4] == 0);
        CHECK(e.reports[5] == 1);
        CHECK(e.reports[6] == 0);           // 1.0 / 0.0: an error, 0
        CHECK(e.reports[7] == (s32)0x80000000); // INT_MIN / -1 wraps instead of trapping
    }
    // seeded random numbers, real clock and menu mode survive a save (VMST)
    osk_script_seed(e.vm, 1234);
    const u32 rs = osk_script_rng_state(e.vm);
    osk_script_tick_real(e.vm, 2.5f);
    const double rt = osk_script_real_time(e.vm);
    CHECK(rt >= 2.5);
    osk_script_set_menu_mode(e.vm, 1);
    CHECK(osk_script_menu_mode(e.vm) == 1);
    osk_script_set_menu_mode(e.vm, 0);
    CHECK(osk_script_menu_mode(e.vm) == 0);
    std::vector<u8> save(64 * 1024);
    u32 n = osk_script_save(e.vm, save.data(), (u32)save.size());
    CHECK(n > 0);
    Env e2;
    CHECK(setup(e2));
    CHECK(osk_script_load(e2.vm, save.data(), n) == OSK_OK);
    CHECK(osk_script_rng_state(e2.vm) == rs);
    CHECK(osk_script_real_time(e2.vm) == rt);
    OskScriptStats st;
    osk_script_stats(e.vm, &st);
    CHECK(st.errors >= 1); // the division by zero was reported
}

// The scripts of everything a long game has met stay: far more than the tables start with. All of them work, come back from a
// save, and take little room in it; a save cut off anywhere is refused before it changes anything.
static void test_many_instances() {
    Env e;
    CHECK(setup(e));
    const u32 cls = nm(e, "TestScript"), total = nm(e, "total"), N = 40000;
    for (u32 i = 0; i < N; i++) {
        if (i % 10 == 0) osk_script_run(e.vm, 0, 0, 0); // the table grows between runs
        const OskScriptInst in = osk_script_instance_create(e.vm, 0x10000 + i, 0, cls);
        CHECK(in != 0);
        if (i % 100 == 0 || !in) {
            OskScriptValue a = osk_script_int(1000);
            CHECK(in && osk_script_call(e.vm, in, nm(e, "SumTo"), &a, 1));
            osk_script_run(e.vm, 0, 0, 0);
        }
    }
    OskScriptStats st;
    osk_script_stats(e.vm, &st);
    CHECK(st.instances >= N);
    OskScriptValue v{};
    CHECK(osk_script_instance_get_var(e.vm, osk_script_instance_find(e.vm, 0x10000 + N - 1, 0, cls), total, &v) == OSK_OK);
    std::vector<u8> save(16 << 20), again(16 << 20);
    const u32 n = osk_script_save(e.vm, save.data(), (u32)save.size());
    CHECK(n > 0 && n / N < 120);
    CHECK(osk_script_save_check(save.data(), n) == OSK_OK);
    for (u32 cut = 0; cut < n; cut += cut < 4000 ? 1 : 70001) CHECK(osk_script_save_check(save.data(), cut) != OSK_OK);
    Env e2;
    CHECK(setup(e2));
    CHECK(osk_script_load(e2.vm, save.data(), n) == OSK_OK);
    CHECK(osk_script_save(e2.vm, again.data(), (u32)again.size()) == n);
    CHECK(std::memcmp(save.data(), again.data(), n) == 0);
    osk_script_vm_destroy(e.vm);
    osk_script_vm_destroy(e2.vm);
}

// 5000 objects that ask for an update at once: the timer table (512) and the event queue (256) grow, nobody is left out,
// and a save made while they wait or while the events are queued loses none either.
static void test_many_timers() {
    Env e;
    CHECK(setup(e));
    const u32 cls = nm(e, "TestScript"), N = 5000;
    std::vector<OskScriptInst> in(N);
    for (u32 i = 0; i < N; i++) {
        if (i % 10 == 0) osk_script_run(e.vm, 0, 0, 0);
        in[i] = osk_script_instance_create(e.vm, 0x10000 + i, 0, cls);
        CHECK(in[i] && osk_script_call(e.vm, in[i], nm(e, "StartTimer"), nullptr, 0));
        osk_script_run(e.vm, 0, 0, 0);
    }
    std::vector<u8> waiting(8 << 20), queued(8 << 20);
    const u32 nw = osk_script_save(e.vm, waiting.data(), (u32)waiting.size());
    osk_script_run(e.vm, 1.f, 1, 0); // all are due: queued, hardly any has run
    const u32 nq = osk_script_save(e.vm, queued.data(), (u32)queued.size());
    osk_script_run(e.vm, 0, 0, 0);
    OskScriptStats st;
    osk_script_stats(e.vm, &st);
    CHECK(st.events_dropped == 0);
    u32 ran = 0;
    for (u32 i = 0; i < N; i++) ran += var_i(e, in[i], "total") == 1000;
    CHECK(ran == N);
    osk_script_vm_destroy(e.vm);
    for (int k = 0; k < 2; k++) {
        Env e2;
        CHECK(setup(e2));
        CHECK(nw && nq && osk_script_load(e2.vm, k ? queued.data() : waiting.data(), k ? nq : nw) == OSK_OK);
        osk_script_run(e2.vm, 1.f, 0, 0);
        ran = 0;
        for (u32 i = 0; i < N; i++) ran += var_i(e2, osk_script_instance_find(e2.vm, 0x10000 + i, 0, nm(e2, "TestScript")), "total") == 1000;
        CHECK(ran == N);
        osk_script_vm_destroy(e2.vm);
    }
}

// What is touched for the first time gets its load event only then: the touch waits until that is through, others do not
// wait for it, and a load event that never ends holds it 5 s, no longer.
static void test_use_waits_for_load() {
    Env e;
    CHECK(setup(e));
    const OskScriptInst in = osk_script_instance_create(e.vm, 0x7000, 0, nm(e, "LoadsScript")), other = osk_script_instance_create(e.vm, 0x7001, 0, nm(e, "LoadsScript"));
    CHECK(in && other);
    OskScriptValue who = osk_script_obj(0x14, 0);
    CHECK(osk_script_send_event_to(e.vm, in, nm(e, "OnLoad"), nullptr, 0) == OSK_OK);
    for (int k = 0; k < 2; k++) CHECK(osk_script_send_event_to(e.vm, in, nm(e, "OnActivate"), &who, 1) == OSK_OK);
    CHECK(osk_script_send_event_to(e.vm, other, nm(e, "OnLoad"), nullptr, 0) == OSK_OK);
    osk_script_run(e.vm, 0, 0, 0);
    osk_script_run(e.vm, 0.5f, 0, 0);
    CHECK(e.reports.empty());
    std::vector<u8> save(1 << 20); // saved while they wait: they are not lost
    const u32 n = osk_script_save(e.vm, save.data(), (u32)save.size());
    osk_script_run(e.vm, 0.6f, 0, 0);
    osk_script_run(e.vm, 0, 0, 0);
    CHECK(osk_script_instance_state(e.vm, in) == nm(e, "ready") && osk_script_instance_state(e.vm, other) == nm(e, "ready"));
    CHECK(e.reports.size() == 2);
    CHECK(n && osk_script_load(e.vm, save.data(), n) == OSK_OK);
    osk_script_vm_destroy(e.vm);
}

// T-P4: async class loading. Engine calls on an object whose classes are loading queue in order (attach -> OnInit ->
// stage fragment) and run once the whole parent chain has arrived; a thread whose instruction needs a missing class
// is suspended and re-runs it; a save flushes the queue with synchronous loads.
static std::vector<u8> make_bindings(Env &e, u32 form, const char *cls = "ChildScript") {
    struct {
        OskScrBindHeader h;
        OskScrBindForm f;
        OskScrBindAttach a;
        OskScrBindFrag g;
    } b{};
    b.h.magic = OSK_SCR_MAGIC_BIND;
    b.h.version = OSK_SCR_VERSION;
    b.h.size = sizeof b;
    b.h.form_count = 1;
    b.h.form_off = offsetof(decltype(b), f);
    b.f.form_id = form;
    b.f.kind = OSK_SCR_BK_REFR;
    b.f.attach_count = 1;
    b.f.attach_off = offsetof(decltype(b), a);
    b.f.frag_count = 1;
    b.f.frag_off = offsetof(decltype(b), g);
    b.a.class_name = nm(e, cls);
    b.g.kind = OSK_SCR_FK_STAGE;
    b.g.index = 10;
    b.g.class_name = nm(e, cls);
    b.g.func_name = nm(e, "Bump");
    std::vector<u8> v(sizeof b);
    std::memcpy(v.data(), &b, sizeof b);
    return v;
}

// Two quests' stages set one after the other: the second's script is there, the first's still on the card. They begin in the
// order they were set (MQ102A 10 names the friend that MQ102 14 sends out of Helgen's cave).
static void test_stage_order() {
    g_arrived.clear();
    g_requested.clear();
    Env e;
    CHECK(setup(e, 4 << 20, true));
    for (const char *c : {"ChildScript", "TestScript", "ObjectReference", "Form"}) g_arrived.insert(nm(e, c));
    osk_script_set_async_classes(e.vm, 1);
    auto first = make_bindings(e, 0x2000, "NoneScript"), second = make_bindings(e, 0x2100);
    CHECK(osk_script_attach_bound(e.vm, second.data(), 0x2100) == 1);
    CHECK(osk_script_run_fragment(e.vm, first.data(), 0x2000, OSK_SCR_FK_STAGE, 10) == OSK_SCRIPT_STACK_DEFERRED);
    CHECK(osk_script_run_fragment(e.vm, second.data(), 0x2100, OSK_SCR_FK_STAGE, 10) == OSK_SCRIPT_STACK_DEFERRED);
    const OskScriptInst in = osk_script_instance_find(e.vm, 0x2100, 0, nm(e, "ChildScript"));
    CHECK(in != 0);
    osk_script_run(e.vm, 0.f, 0, 0);
    CHECK(var_i(e, in, "::Count_var") != 7); // not past the first
    OskScriptStats st;
    osk_script_stats(e.vm, &st);
    CHECK(st.deferred_now == 2);
    arrive();
    for (int k = 0; k < 3; k++) osk_script_run(e.vm, 0.f, 0, 0);
    CHECK(var_i(e, in, "::Count_var") == 7);
    osk_script_stats(e.vm, &st);
    CHECK(st.deferred_now == 0);
}

static void test_async_classes() {
    g_arrived.clear();
    g_requested.clear();
    Env e;
    CHECK(setup(e, 4 << 20, true));
    osk_script_set_async_classes(e.vm, 1);
    auto bind = make_bindings(e, 0x2000);
    const u32 child = nm(e, "ChildScript");
    CHECK(osk_script_attach_bound(e.vm, bind.data(), 0x2000) == 0);  // queued: ChildScript not resident
    CHECK(osk_script_send_event(e.vm, osk_script_obj(0x2000, 0), nm(e, "OnInit"), nullptr, 0) == OSK_OK);
    CHECK(osk_script_run_fragment(e.vm, bind.data(), 0x2000, OSK_SCR_FK_STAGE, 10) == OSK_SCRIPT_STACK_DEFERRED);
    OskScriptStats st;
    osk_script_stats(e.vm, &st);
    CHECK(st.deferred_now == 3 && st.classes_pending == 1);
    int rounds = 0;
    for (; rounds < 10; rounds++) {
        osk_script_run(e.vm, 0.f, 0, 0);
        osk_script_stats(e.vm, &st);
        if (!st.deferred_now) break;
        CHECK(osk_script_instance_find(e.vm, 0x2000, 0, child) == 0);
        arrive();
    }
    CHECK(rounds == 4);  // ChildScript -> TestScript -> ObjectReference -> Form
    OskScriptInst in = osk_script_instance_find(e.vm, 0x2000, 0, child);
    CHECK(in != 0);
    CHECK(var_i(e, in, "total") == 100);     // OnInit delivered once, after the attach
    CHECK(var_i(e, in, "::Count_var") == 7);  // stage fragment ran on the attached instance
    // a static call into a class still loading suspends the thread; it re-runs the call when the class arrives
    e.reports.clear();
    CHECK(osk_script_call(e.vm, in, nm(e, "CallLazy"), nullptr, 0) != 0);
    osk_script_run(e.vm, 0.f, 0, 0);
    osk_script_stats(e.vm, &st);
    CHECK(e.reports.empty() && st.stacks_class_wait == 1 && st.class_suspends >= 1);
    CHECK(arrive() == 1);
    osk_script_run(e.vm, 0.f, 0, 0);
    CHECK(e.reports.size() == 1 && e.reports[0] == 42);
    osk_script_stats(e.vm, &st);
    CHECK(st.errors == 0 && st.stacks_class_wait == 0 && st.classes_pending == 0);
    const u32 requests = st.class_requests;

    // save while calls are queued: the save attaches them first (synchronous loads), the blob has the instance
    g_arrived.clear();
    g_requested.clear();
    Env e2;
    CHECK(setup(e2, 4 << 20, true));
    osk_script_set_async_classes(e2.vm, 1);
    auto bind2 = make_bindings(e2, 0x2001);
    CHECK(osk_script_attach_bound(e2.vm, bind2.data(), 0x2001) == 0);
    CHECK(osk_script_send_event(e2.vm, osk_script_obj(0x2001, 0), nm(e2, "OnInit"), nullptr, 0) == OSK_OK);
    std::vector<u8> save(64 * 1024);
    u32 n = osk_script_save(e2.vm, save.data(), (u32)save.size());
    CHECK(n > 0);
    osk_script_stats(e2.vm, &st);
    CHECK(st.deferred_now == 0);
    OskScriptInst in2 = osk_script_instance_find(e2.vm, 0x2001, 0, nm(e2, "ChildScript"));
    CHECK(in2 != 0);
    osk_script_run(e2.vm, 0.f, 0, 0);
    CHECK(var_i(e2, in2, "total") == 100);
    Env e3;  // and it loads (synchronously) into an async VM
    CHECK(setup(e3, 4 << 20, true));
    osk_script_set_async_classes(e3.vm, 1);
    CHECK(osk_script_load(e3.vm, save.data(), n) == OSK_OK);
    CHECK(osk_script_instance_find(e3.vm, 0x2001, 0, nm(e3, "ChildScript")) != 0);
    std::printf("async classes: %d rounds for a 4-class chain, %u requests\n", rounds, requests);
}

#include <chrono>
static void bench(Env &e) {
    // HOST interpreter throughput on a tight arithmetic/branch loop (SumTo: 5 instructions per iteration).
    OskScriptInst in = osk_script_instance_find(e.vm, 0x1000, 0, nm(e, "TestScript"));
    OskScriptValue a = osk_script_int(400000);
    osk_script_call(e.vm, in, nm(e, "SumTo"), &a, 1);
    auto t0 = std::chrono::steady_clock::now();
    u64 n = osk_script_run(e.vm, 0, 0, 0);
    double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    std::printf("HOST bench: %llu instructions in %.3f ms = %.1f M instr/s (tight loop, no natives)\n",
                (unsigned long long)n, s * 1000, n / s / 1e6);
}

static void test_audit_fixes() {
    // Tests for:
    //  - Item 8: save/load of arrays with > 128 elements (no stream desync) + corrupt huge array length rejection
    //  - Item 9: loop_cap enforced on backward OP_JMPT / OP_JMPF loops
    //  - Item 10: repeating real-time timer catches up after large dt without burst firing
    //  - Item 11: signed int overflow wrap (IADD/ISUB/IMUL/INEG) + STK2 nregs lower-bound validation
    //  - Item 18: OP_CALLMETHOD does NOT wrongly devirtualize when a subclass overrides a native method
    enum : u8 { ISUB = 0x03, INEG = 0x0B };
    std::vector<Obj> objs;
    {
        Obj o;
        o.name = "Form";
        State s;
        s.fns.push_back(native_fn("RegisterForUpdate", "None", {{"Float", "afInterval"}}, false));
        s.fns.push_back(native_fn("DoAction", "Int", {}, false));
        s.fns.push_back(empty_fn("OnUpdate"));
        o.states.push_back(s);
        objs.push_back(o);
    }
    {
        Obj o;
        o.name = "Utility";
        State s;
        s.fns.push_back(native_fn("Wait", "None", {{"Float", "afSeconds"}}, true));
        o.states.push_back(s);
        objs.push_back(o);
    }
    {
        // SubOverride overrides Form.DoAction (native) with a Papyrus script method returning 777!
        Obj o;
        o.name = "SubOverride";
        o.parent = "Form";
        State s;
        Fn f;
        f.name = "DoAction";
        f.ret = "Int";
        f.code = {op(RET, {N(777)})};
        s.fns.push_back(f);
        o.states.push_back(s);
        objs.push_back(o);
    }
    {
        Obj o;
        o.name = "AuditScript";
        o.parent = "Form";
        o.vars = {{"Int[]", "::BigArr_var", None()}, {"Int", "::Sentinel_var", N(0)}, {"Int", "ticks", N(0)},
                  {"Int", "ov_add", N(0)}, {"Int", "ov_sub", N(0)}, {"Int", "ov_mul", N(0)}, {"Int", "ov_neg", N(0)},
                  {"Int", "call_res", N(0)}, {"Int", "wait_done", N(0)}, {"Actor", "::Who_var", None()}};
        {
            Prop p; p.type = "Actor"; p.name = "Who"; p.flags = 7; p.autovar = "::Who_var";
            o.props.push_back(p);
        }
        {
            Prop p; p.type = "Int[]"; p.name = "BigArr"; p.flags = 7; p.autovar = "::BigArr_var";
            o.props.push_back(p);
        }
        {
            Prop p; p.type = "Int"; p.name = "Sentinel"; p.flags = 7; p.autovar = "::Sentinel_var";
            o.props.push_back(p);
        }
        State s;
        {
            Fn f;  // OnUpdate: ticks += 1
            f.name = "OnUpdate";
            f.code = {op(IADD, {I("ticks"), I("ticks"), N(1)})};
            s.fns.push_back(f);
        }
        {
            Fn f;  // StartRepeating(interval)
            f.name = "StartRepeating";
            f.params = {{"Float", "iv"}};
            f.locals = {{"None", "::n"}};
            f.code = {call(CALLMETHOD, {I("RegisterForUpdate"), I("self"), I("::n")}, {I("iv")})};
            s.fns.push_back(f);
        }
        {
            Fn f;  // LoopJmpt(): tight infinite loop using backward JMPT
            f.name = "LoopJmpt";
            f.locals = {{"Bool", "b"}};
            f.code = {op(ASSIGN, {I("b"), B(true)}), op(JMPT, {I("b"), N(0)})};  // offset 0 -> jumps to itself
            s.fns.push_back(f);
        }
        {
            Fn f;  // LoopJmpf(): tight infinite loop using backward JMPF
            f.name = "LoopJmpf";
            f.locals = {{"Bool", "b"}};
            f.code = {op(ASSIGN, {I("b"), B(false)}), op(JMPF, {I("b"), N(0)})};
            s.fns.push_back(f);
        }
        {
            Fn f;  // TestOverflow(): exercises INT32_MAX+1, INT32_MIN-1, INT32_MIN*-1, -INT32_MIN
            f.name = "TestOverflow";
            f.locals = {{"Int", "mx"}, {"Int", "mn"}};
            f.code = {op(ASSIGN, {I("mx"), N(2147483647)}),
                      op(IADD, {I("ov_add"), I("mx"), N(1)}),
                      op(ASSIGN, {I("mn"), I("ov_add")}),  // INT32_MIN
                      op(ISUB, {I("ov_sub"), I("mn"), N(1)}),
                      op(IMUL, {I("ov_mul"), I("mn"), N(-1)}),
                      op(INEG, {I("ov_neg"), I("mn")})};
            s.fns.push_back(f);
        }
        {
            Fn f;  // CallVirt(Form target): static type is Form, runtime may be SubOverride!
            f.name = "CallVirt";
            f.params = {{"Form", "target"}};
            f.code = {call(CALLMETHOD, {I("DoAction"), I("target"), I("call_res")}, {})};
            s.fns.push_back(f);
        }
        {
            Fn f;  // WaitOne(): Utility.Wait(1.0); wait_done = 1
            f.name = "WaitOne";
            f.locals = {{"None", "::n"}, {"Int", "a"}, {"Int", "b"}};
            f.code = {op(ASSIGN, {I("a"), N(11)}), op(ASSIGN, {I("b"), N(22)}),
                      call(CALLSTATIC, {I("Utility"), I("Wait"), I("::n")}, {F(1.f)}),
                      op(ASSIGN, {I("wait_done"), N(1)})};
            s.fns.push_back(f);
        }
        o.states.push_back(s);
        objs.push_back(o);
    }

    script::Compiler comp;
    for (auto &o : objs) {
        Writer w;
        auto bytes = w.build(o);
        auto pf = std::make_unique<pex::File>();
        std::string err;
        CHECK(pex::parse(bytes.data(), bytes.size(), *pf, &err));
        comp.add(std::move(pf));
    }
    std::string err;
    CHECK(comp.compile(&err));
    auto index_bytes = comp.index_payload();
    std::map<u32, std::vector<u8>> class_blobs;
    for (auto *c : comp.classes()) class_blobs[c->name_id] = c->payload;

    auto make_vm = [&]() -> std::pair<OskScriptVM *, std::vector<u8>> {
        std::vector<u8> mem(2u << 20);
        OskScriptConfig cfg{};
        cfg.mem = mem.data();
        cfg.mem_size = mem.size();
        cfg.max_instances = 64;
        cfg.max_stacks = 16;
        cfg.max_strings = 256;
        cfg.max_arrays = 64;
        cfg.max_timers = 32;
        cfg.load_class = [](void *u, u32 cid, u64, u32 *sz) -> const void * {
            auto *m = (std::map<u32, std::vector<u8>> *)u;
            auto it = m->find(cid);
            if (it == m->end()) return nullptr;
            *sz = (u32)it->second.size();
            return it->second.data();
        };
        cfg.loader_user = &class_blobs;
        OskScriptVM *vm = osk_script_vm_create(&cfg, index_bytes.data(), (u32)index_bytes.size());
        CHECK(vm != nullptr);
        osk_script_bind_native(vm, "Form", "DoAction", [](OskScriptCall *c, void *) -> int {
            c->ret = osk_script_int(111);
            return OSK_SCRIPT_DONE;
        }, nullptr);
        return {vm, std::move(mem)};
    };

    // 1. Item 18: OP_CALLMETHOD devirtualization
    {
        auto [vm, mem] = make_vm();
        OskScriptInst host = osk_script_instance_create(vm, 0x100, 0, osk_script_name(vm, "AuditScript"));
        OskScriptInst sub = osk_script_instance_create(vm, 0x200, 0, osk_script_name(vm, "SubOverride"));
        CHECK(host && sub);
        // Calling CallVirt(0x200) must invoke SubOverride.DoAction -> 777!
        OskScriptValue arg = osk_script_obj(0x200, 0);
        osk_script_call(vm, host, osk_script_name(vm, "CallVirt"), &arg, 1);
        osk_script_run(vm, 0.f, 0, 0);
        OskScriptValue r{};
        CHECK(osk_script_instance_get_var(vm, host, osk_script_name(vm, "call_res"), &r) == OSK_OK && r.v.i == 777);
        // Calling CallVirt(0x300) (plain Form without SubOverride) falls back to native Form.DoAction -> 111!
        arg = osk_script_obj(0x300, 0);
        osk_script_call(vm, host, osk_script_name(vm, "CallVirt"), &arg, 1);
        osk_script_run(vm, 0.f, 0, 0);
        CHECK(osk_script_instance_get_var(vm, host, osk_script_name(vm, "call_res"), &r) == OSK_OK && r.v.i == 111);
        osk_script_vm_destroy(vm);
    }

    // 2. Item 8: Array > 128 save/load round-trip (no stream corruption)
    {
        auto [vm, mem] = make_vm();
        OskScriptInst in = osk_script_instance_create(vm, 0x100, 0, osk_script_name(vm, "AuditScript"));
        OskScriptValue arr = osk_script_array_new(vm, OSK_SCR_T_INT, 200);
        u32 alen = 0;
        OskScriptValue *ad = osk_script_array_data(vm, arr, &alen);
        CHECK(ad && alen == 200);
        for (u32 i = 0; i < 200; i++) ad[i] = osk_script_int((s32)(i * 3 + 7));
        CHECK(osk_script_instance_set_property(vm, in, osk_script_name(vm, "BigArr"), arr) == OSK_OK);
        CHECK(osk_script_instance_set_property(vm, in, osk_script_name(vm, "Sentinel"), osk_script_int(987654)) == OSK_OK);
        std::vector<u8> blob(64 * 1024);
        u32 n = osk_script_save(vm, blob.data(), (u32)blob.size());
        CHECK(n > 0);
        osk_script_vm_destroy(vm);

        auto [vm2, mem2] = make_vm();
        CHECK(osk_script_load(vm2, blob.data(), n) == OSK_OK);
        OskScriptInst in2 = osk_script_instance_find(vm2, 0x100, 0, osk_script_name(vm2, "AuditScript"));
        CHECK(in2 != 0);
        OskScriptValue s2{}, a2{};
        CHECK(osk_script_instance_get_var(vm2, in2, osk_script_name(vm2, "::Sentinel_var"), &s2) == OSK_OK && s2.v.i == 987654);
        CHECK(osk_script_instance_get_var(vm2, in2, osk_script_name(vm2, "::BigArr_var"), &a2) == OSK_OK);
        u32 alen2 = 0;
        OskScriptValue *ad2 = osk_script_array_data(vm2, a2, &alen2);
        CHECK(ad2 && alen2 == 200 && ad2[0].v.i == 7 && ad2[199].v.i == 199 * 3 + 7);
        osk_script_vm_destroy(vm2);
    }

    // 2b. The object resolver: a property the data fills with a form of another kind than the property's class (an
    //     ActorBase in an Actor property: a unique NPC_'s reference) gets what the host maps it to; the rest is kept.
    {
        auto [vm, mem] = make_vm();
        static u32 s_cls_seen;
        s_cls_seen = 0;
        const u32 actor_cls = osk_script_name(vm, "Actor");
        osk_script_set_object_resolver(vm, [](void *u, u32 form, u32 cls) -> u32 {
            s_cls_seen = cls;
            return form == 0x500 && cls == *(const u32 *)u ? 0x600u : 0u;
        }, (void *)&actor_cls);
        OskScriptInst in = osk_script_instance_create(vm, 0x100, 0, osk_script_name(vm, "AuditScript"));
        OskScriptValue r{};
        CHECK(osk_script_instance_set_property(vm, in, osk_script_name(vm, "Who"), osk_script_obj(0x500, 0)) == OSK_OK);
        CHECK(osk_script_instance_get_var(vm, in, osk_script_name(vm, "::Who_var"), &r) == OSK_OK && r.v.u == 0x600 && s_cls_seen == actor_cls);
        CHECK(osk_script_instance_set_property(vm, in, osk_script_name(vm, "Who"), osk_script_obj(0x501, 0)) == OSK_OK);
        CHECK(osk_script_instance_get_var(vm, in, osk_script_name(vm, "::Who_var"), &r) == OSK_OK && r.v.u == 0x501);
        CHECK(osk_script_instance_set_property(vm, in, osk_script_name(vm, "Who"), osk_script_obj(0x500, 3)) == OSK_OK); // an alias: kept
        CHECK(osk_script_instance_get_var(vm, in, osk_script_name(vm, "::Who_var"), &r) == OSK_OK && r.v.u == 0x500 && r.aux == 3);
        s_cls_seen = 0;
        CHECK(osk_script_instance_set_property(vm, in, osk_script_name(vm, "Sentinel"), osk_script_int(5)) == OSK_OK && s_cls_seen == 0);
        osk_script_vm_destroy(vm);
    }

    // 3. Item 9: Loop cap on backward OP_JMPT and OP_JMPF
    {
        auto [vm, mem] = make_vm();
        OskScriptInst in = osk_script_instance_create(vm, 0x100, 0, osk_script_name(vm, "AuditScript"));
        osk_script_call(vm, in, osk_script_name(vm, "LoopJmpt"), nullptr, 0);
        osk_script_run(vm, 0.f, 50000, 0);
        OskScriptStats st{};
        osk_script_stats(vm, &st);
        CHECK(st.loop_yields >= 1);
        osk_script_vm_destroy(vm);

        auto [vm2, mem2] = make_vm();
        OskScriptInst in2 = osk_script_instance_create(vm2, 0x100, 0, osk_script_name(vm2, "AuditScript"));
        osk_script_call(vm2, in2, osk_script_name(vm2, "LoopJmpf"), nullptr, 0);
        osk_script_run(vm2, 0.f, 50000, 0);
        osk_script_stats(vm2, &st);
        CHECK(st.loop_yields >= 1);
        osk_script_vm_destroy(vm2);
    }

    // 4. Item 10: Repeating real-time timer catches up after large dt without burst firing
    {
        auto [vm, mem] = make_vm();
        OskScriptInst in = osk_script_instance_create(vm, 0x100, 0, osk_script_name(vm, "AuditScript"));
        OskScriptValue iv = osk_script_float(0.1f);
        osk_script_call(vm, in, osk_script_name(vm, "StartRepeating"), &iv, 1);
        osk_script_run(vm, 0.f, 0, 0);
        // Simulate a 5-second hitch: timer fires ONCE and re-arms ahead of vm->time (not 50 backlog fires!)
        osk_script_run(vm, 5.0f, 0, 0);
        OskScriptValue t{};
        CHECK(osk_script_instance_get_var(vm, in, osk_script_name(vm, "ticks"), &t) == OSK_OK && t.v.i == 1);
        // Next small frame (0.016s < 0.1s interval): must NOT burst-fire!
        osk_script_run(vm, 0.016f, 0, 0);
        CHECK(osk_script_instance_get_var(vm, in, osk_script_name(vm, "ticks"), &t) == OSK_OK && t.v.i == 1);
        // After full interval elapses (0.1s): fires again cleanly (ticks == 2)
        osk_script_run(vm, 0.1f, 0, 0);
        CHECK(osk_script_instance_get_var(vm, in, osk_script_name(vm, "ticks"), &t) == OSK_OK && t.v.i == 2);
        osk_script_vm_destroy(vm);
    }

    // 5. Item 11: Signed integer overflow wrapping + STK2 nregs lower-bound rejection
    {
        auto [vm, mem] = make_vm();
        OskScriptInst in = osk_script_instance_create(vm, 0x100, 0, osk_script_name(vm, "AuditScript"));
        osk_script_call(vm, in, osk_script_name(vm, "TestOverflow"), nullptr, 0);
        osk_script_run(vm, 0.f, 0, 0);
        OskScriptValue v{};
        CHECK(osk_script_instance_get_var(vm, in, osk_script_name(vm, "ov_add"), &v) == OSK_OK && (u32)v.v.i == 0x80000000u);
        CHECK(osk_script_instance_get_var(vm, in, osk_script_name(vm, "ov_sub"), &v) == OSK_OK && v.v.i == 2147483647);
        CHECK(osk_script_instance_get_var(vm, in, osk_script_name(vm, "ov_mul"), &v) == OSK_OK && (u32)v.v.i == 0x80000000u);
        CHECK(osk_script_instance_get_var(vm, in, osk_script_name(vm, "ov_neg"), &v) == OSK_OK && (u32)v.v.i == 0x80000000u);

        // Save a waiting stack and tamper nregs down to 0 -> load_stack must drop it safely (stacks_restored == 0)
        osk_script_call(vm, in, osk_script_name(vm, "WaitOne"), nullptr, 0);
        osk_script_run(vm, 0.f, 0, 0);
        std::vector<u8> blob(64 * 1024);
        u32 n = osk_script_save(vm, blob.data(), (u32)blob.size());
        CHECK(n > 0);
        // Find STK2 section and locate WaitOne's nregs (at the end of the single STK2 entry, which is also the end of blob)
        // Because WaitOne has 3 regs (all 1-byte or 5-byte values) at the tail, truncate nregs to 0 in a copy of STK2:
        u32 stk_pos = 0;
        for (u32 p = 0; p + 8 <= n; p++)
            if (blob[p] == 'S' && blob[p + 1] == 'T' && blob[p + 2] == 'K' && blob[p + 3] == '2') { stk_pos = p; break; }
        CHECK(stk_pos > 0);
        // Sanity check: unmodified blob restores 1 stack
        {
            auto [vm2, mem2] = make_vm();
            CHECK(osk_script_load(vm2, blob.data(), n) == OSK_OK);
            OskScriptStats st{};
            osk_script_stats(vm2, &st);
            CHECK(st.stacks_restored == 1);
            osk_script_vm_destroy(vm2);
        }
        // Find nregs = 3 (u32) followed by 3 values (None/Int/Int) right at end of blob:
        // WaitOne has 3 locals (::n = None 1B, a = Int 5B, b = Int 5B -> 11 bytes after nregs).
        if (n >= 15) {
            u32 nregs_val = 0;
            std::memcpy(&nregs_val, blob.data() + n - 15, 4);
            CHECK(nregs_val == 3u);
            if (nregs_val == 3u) {
                std::vector<u8> bad(blob.begin(), blob.begin() + (n - 11));
                u32 zero = 0;
                std::memcpy(bad.data() + n - 15, &zero, 4);
                auto [vm3, mem3] = make_vm();
                CHECK(osk_script_load(vm3, bad.data(), (u32)bad.size()) == OSK_OK);
                OskScriptStats st{};
                osk_script_stats(vm3, &st);
                CHECK(st.stacks_restored == 0 && st.stacks_live == 0);
                osk_script_vm_destroy(vm3);
            }
        }
        osk_script_vm_destroy(vm);
    }
}

// The clocks a script can register on: OnUpdate (game seconds), OnUpdateGameTime (hours of the game's clock), each with
// its Unregister, and the real clock and the menu flag scripts ask for.
static void test_timers_and_clocks() {
    Env e;
    for (auto &o : [] {
             std::vector<Obj> v;
             Obj fo;
             fo.name = "Form";
             State fs;
             for (const char *n : {"RegisterForSingleUpdate", "RegisterForUpdate", "RegisterForSingleUpdateGameTime", "RegisterForUpdateGameTime"})
                 fs.fns.push_back(native_fn(n, "None", {{"Float", "t"}}, false));
             for (const char *n : {"UnregisterForUpdate", "UnregisterForUpdateGameTime"}) fs.fns.push_back(native_fn(n, "None", {}, false));
             fo.states.push_back(fs);
             v.push_back(fo);
             Obj ut;
             ut.name = "Utility";
             State us;
             us.fns.push_back(native_fn("GetCurrentRealTime", "Float", {}, true));
             us.fns.push_back(native_fn("IsInMenuMode", "Bool", {}, true));
             ut.states.push_back(us);
             v.push_back(ut);
             Obj t;
             t.name = "Clock";
             t.parent = "Form";
             t.vars = {{"Int", "ticks", N(0)}, {"Int", "hours", N(0)}, {"Float", "real", F(-1.f)}, {"Bool", "menu", B(false)}};
             State s;
             auto add = [&](const char *name, std::vector<std::pair<std::string, std::string>> params, std::vector<Ins> code) {
                 Fn f;
                 f.name = name;
                 f.params = std::move(params);
                 f.locals = {{"None", "::n"}};
                 f.code = std::move(code);
                 s.fns.push_back(f);
             };
             add("OnUpdate", {}, {op(IADD, {I("ticks"), I("ticks"), N(1)})});
             add("OnUpdateGameTime", {}, {op(IADD, {I("hours"), I("hours"), N(1)})});
             const char *fwd[][2] = {{"Once", "RegisterForSingleUpdate"}, {"Every", "RegisterForUpdate"}, {"OnceGT", "RegisterForSingleUpdateGameTime"}, {"EveryGT", "RegisterForUpdateGameTime"}};
             for (auto &f : fwd) add(f[0], {{"Float", "t"}}, {call(CALLMETHOD, {I(f[1]), I("self"), I("::n")}, {I("t")})});
             add("Stop", {}, {call(CALLMETHOD, {I("UnregisterForUpdate"), I("self"), I("::n")}, {})});
             add("StopGT", {}, {call(CALLMETHOD, {I("UnregisterForUpdateGameTime"), I("self"), I("::n")}, {})});
             add("Ask", {}, {call(CALLSTATIC, {I("Utility"), I("GetCurrentRealTime"), I("real")}, {}), call(CALLSTATIC, {I("Utility"), I("IsInMenuMode"), I("menu")}, {})});
             t.states.push_back(s);
             v.push_back(t);
             return v;
         }()) {
        Writer w;
        auto bytes = w.build(o);
        auto f = std::make_unique<pex::File>();
        std::string err;
        CHECK(pex::parse(bytes.data(), bytes.size(), *f, &err));
        e.comp.add(std::move(f));
    }
    std::string err;
    CHECK(e.comp.compile(&err));
    for (auto *c : e.comp.classes()) e.by_id[c->name_id] = c;
    e.index = e.comp.index_payload();
    auto make = [&](std::vector<u8> &mem) {
        mem.assign(2u << 20, 0);
        OskScriptConfig cfg{};
        cfg.mem = mem.data(), cfg.mem_size = mem.size();
        cfg.max_instances = 16, cfg.max_stacks = 8, cfg.max_strings = 64, cfg.max_arrays = 8, cfg.max_timers = 16;
        cfg.load_class = loader, cfg.loader_user = &e;
        return osk_script_vm_create(&cfg, e.index.data(), (u32)e.index.size());
    };
    e.vm = make(e.mem);
    CHECK(e.vm != nullptr);
    if (!e.vm) return;
    const OskScriptInst a = osk_script_instance_create(e.vm, 0x500, 0, nm(e, "Clock")), b = osk_script_instance_create(e.vm, 0x501, 0, nm(e, "Clock"));
    CHECK(a && b);
    double hours = 100.0;
    auto sec = [&](f32 dt) { osk_script_run(e.vm, dt, 0, 0); };
    auto clock = [&](double h) { osk_script_set_game_hours(e.vm, hours += h); osk_script_run(e.vm, 0.f, 0, 0); osk_script_run(e.vm, 0.f, 0, 0); };
    auto tell = [&](OskScriptInst in, const char *fn, f32 t) { OskScriptValue v = osk_script_float(t); osk_script_call(e.vm, in, nm(e, fn), &v, 1); sec(0.f); };
    auto stop = [&](OskScriptInst in, const char *fn) { osk_script_call(e.vm, in, nm(e, fn), nullptr, 0); sec(0.f); };
    auto ticks = [&](OskScriptInst in) { return var_i(e, in, "ticks"); };
    auto hrs = [&](OskScriptInst in) { return var_i(e, in, "hours"); };
    clock(0.0);

    // RegisterForSingleUpdateGameTime: once, when the game's clock gets there; real seconds do not matter
    tell(a, "OnceGT", 2.f);
    CHECK(osk_script_next_game_timer(e.vm, 0x500) == 102.0 && osk_script_next_game_timer(e.vm, 0x501) < 0);
    sec(60.f);
    clock(1.9);
    CHECK(hrs(a) == 0);
    clock(0.2);
    CHECK(hrs(a) == 1 && hrs(b) == 0 && ticks(a) == 0);
    clock(10.0);
    CHECK(hrs(a) == 1 && osk_script_next_game_timer(e.vm, 0) < 0);

    // RegisterForUpdateGameTime: again and again, until UnregisterForUpdateGameTime; another object's goes on
    tell(a, "EveryGT", 1.f), tell(b, "EveryGT", 1.f);
    for (int i = 0; i < 3; i++) clock(1.01);
    CHECK(hrs(a) == 4 && hrs(b) == 3);
    stop(a, "Stop"); // the other kind of registration
    clock(1.01);
    CHECK(hrs(a) == 5 && hrs(b) == 4);
    stop(a, "StopGT");
    for (int i = 0; i < 3; i++) clock(1.01);
    CHECK(hrs(a) == 5 && hrs(b) == 7);
    stop(b, "StopGT");

    // UnregisterForUpdate: a pending single one, and a repeating one; the game-time one stays
    tell(a, "Once", 1.f), tell(b, "Once", 1.f);
    stop(a, "Stop");
    sec(1.1f), sec(0.f);
    CHECK(ticks(a) == 0 && ticks(b) == 1);
    sec(5.f), sec(0.f);
    CHECK(ticks(b) == 1);
    tell(a, "Every", 0.5f), tell(a, "OnceGT", 1.f);
    for (int i = 0; i < 4; i++) sec(0.51f);
    sec(0.f);
    CHECK(ticks(a) == 4);
    stop(a, "StopGT");
    sec(0.51f), sec(0.f);
    CHECK(ticks(a) == 5);
    clock(2.0);
    CHECK(hrs(a) == 5);
    tell(a, "OnceGT", 1.f), stop(a, "Stop");
    sec(5.f), sec(0.f);
    CHECK(ticks(a) == 5);
    clock(1.1);
    CHECK(hrs(a) == 6);

    // the timers are in the save: a loaded game goes on where it was, with those that were taken back gone
    tell(a, "OnceGT", 3.f), tell(b, "EveryGT", 1.f), stop(b, "StopGT");
    std::vector<u8> save(64 * 1024);
    const u32 n = osk_script_save(e.vm, save.data(), (u32)save.size());
    CHECK(n > 0);
    std::vector<u8> mem2;
    OskScriptVM *first = e.vm, *vm2 = make(mem2);
    osk_script_set_game_hours(vm2, hours); // as osk_quest_load does: the timers are saved as what is left of them
    CHECK(vm2 && osk_script_load(vm2, save.data(), n) == OSK_OK);
    e.vm = vm2;
    const OskScriptInst a2 = osk_script_instance_find(vm2, 0x500, 0, nm(e, "Clock")), b2 = osk_script_instance_find(vm2, 0x501, 0, nm(e, "Clock"));
    clock(2.5);
    CHECK(hrs(a2) == 6);
    clock(1.0);
    CHECK(hrs(a2) == 7 && hrs(b2) == 7);
    e.vm = first;

    // Utility.GetCurrentRealTime / IsInMenuMode: real seconds also pass in a menu, game seconds and Waits do not
    auto real = [&] {
        osk_script_call(e.vm, a, nm(e, "Ask"), nullptr, 0);
        osk_script_run(e.vm, 0.f, 0, 0);
        OskScriptValue v{};
        osk_script_instance_get_var(e.vm, a, nm(e, "real"), &v);
        return v.v.f;
    };
    const f32 r0 = real();
    CHECK(r0 > 0.f && var_i(e, a, "menu") == 0);
    sec(1.5f);
    CHECK(std::fabs(real() - r0 - 1.5f) < 1e-3f);
    const double t0 = osk_script_time(e.vm);
    osk_script_set_menu_mode(e.vm, 1);
    osk_script_tick_real(e.vm, 2.f);
    CHECK(std::fabs(real() - r0 - 3.5f) < 1e-3f && var_i(e, a, "menu") == 1 && osk_script_time(e.vm) == t0);
    osk_script_set_menu_mode(e.vm, 0);
    CHECK(std::fabs(real() - r0 - 3.5f) < 1e-3f && var_i(e, a, "menu") == 0);
    osk_script_vm_destroy(vm2);
    osk_script_vm_destroy(e.vm);
}

// Events with as many arguments as the longest vanilla ones have: through the queue, behind classes that are still
// loading, and through a save made while they wait.
static void test_long_events() {
    OskScriptValue trap[10], full[OSK_SCRIPT_MAX_EVENT_ARGS + 1];
    trap[0] = osk_script_obj(0x14, 0);
    for (int i = 1; i < 7; i++) trap[i] = osk_script_float(1.5f * (f32)i);
    trap[7] = osk_script_int(3), trap[8] = osk_script_bool(1), trap[9] = osk_script_int(4);
    for (int i = 0; i <= OSK_SCRIPT_MAX_EVENT_ARGS; i++) full[i] = osk_script_int(100 + i);
    std::vector<s32> want;
    for (const auto &v : trap) want.push_back(v.v.i);
    for (int i = 0; i < OSK_SCRIPT_MAX_EVENT_ARGS; i++) want.push_back(100 + i);
    const OskScriptValue ref = osk_script_obj(0x3000, 0);
    auto send = [&](Env &e) {
        CHECK(osk_script_send_event(e.vm, ref, nm(e, "OnTrapHit"), trap, 10) == OSK_OK);
        CHECK(osk_script_send_event(e.vm, ref, nm(e, "OnFull"), full, OSK_SCRIPT_MAX_EVENT_ARGS) == OSK_OK);
    };
    Env e;
    CHECK(setup(e));
    auto bind = make_bindings(e, 0x3000);
    CHECK(osk_script_attach_bound(e.vm, bind.data(), 0x3000) == 1);
    CHECK(osk_script_send_event(e.vm, ref, nm(e, "OnFull"), full, OSK_SCRIPT_MAX_EVENT_ARGS + 1) != OSK_OK); // one too many is refused
    send(e);
    std::vector<u8> save(64 * 1024);
    const u32 n = osk_script_save(e.vm, save.data(), (u32)save.size()); // both still in the queue
    CHECK(n > 0);
    osk_script_run(e.vm, 0.f, 0, 0);
    CHECK(e.reports == want);
    Env e2;
    CHECK(setup(e2));
    CHECK(osk_script_load(e2.vm, save.data(), n) == OSK_OK);
    osk_script_run(e2.vm, 0.f, 0, 0);
    CHECK(e2.reports == want);
    g_arrived.clear(), g_requested.clear();
    Env e3;
    CHECK(setup(e3, 4 << 20, true));
    osk_script_set_async_classes(e3.vm, 1);
    auto bind3 = make_bindings(e3, 0x3000);
    CHECK(osk_script_attach_bound(e3.vm, bind3.data(), 0x3000) == 0);
    send(e3);
    for (int i = 0; i < 10; i++) osk_script_run(e3.vm, 0.f, 0, 0), arrive();
    CHECK(e3.reports == want);
}

// A placed value of a property with a Set function goes through that function at attach (the reference's after its base's),
// before the script's first event, also with every thread busy, and again when the bindings are applied anew.
static void test_bound_setters() {
    struct Bind {
        OskScrBindHeader h;
        OskScrBindForm f[2];
        OskScrBindAttach a[2];
        OskScrBindProp p[4];
    };
    auto bindings = [](Env &e, s32 base_limit, s32 ref_limit, s32 slow) {
        Bind b{};
        b.h.magic = OSK_SCR_MAGIC_BIND, b.h.version = OSK_SCR_VERSION, b.h.size = sizeof b;
        b.h.form_count = 2, b.h.form_off = offsetof(Bind, f);
        for (u32 i = 0; i < 2; i++) {
            b.f[i].form_id = i ? 0x2000 : 0x1000, b.f[i].kind = OSK_SCR_BK_REFR;
            b.f[i].attach_count = 1, b.f[i].attach_off = (u32)(offsetof(Bind, a) + i * sizeof b.a[0]);
            b.a[i].class_name = nm(e, "ChildScript");
            b.a[i].prop_count = i ? 2 : 1, b.a[i].prop_off = (u32)(offsetof(Bind, p) + i * sizeof b.p[0]);
        }
        b.p[0].name = nm(e, "Limit"), b.p[0].value = osk_script_int(base_limit);
        b.p[1].name = nm(e, "Limit"), b.p[1].value = osk_script_int(ref_limit);
        b.p[2].name = nm(e, "Slow"), b.p[2].value = osk_script_int(slow);
        std::vector<u8> v(sizeof b);
        std::memcpy(v.data(), &b, sizeof b);
        return v;
    };
    Env e;
    CHECK(setup(e));
    auto bind = bindings(e, 12, 34, 56);
    CHECK(osk_script_attach_reference(e.vm, bind.data(), 0x2000, 0x1000) == 2);
    const OskScriptInst in = osk_script_instance_find(e.vm, 0x2000, 0, nm(e, "ChildScript"));
    CHECK(in && var_i(e, in, "limit_v") == 34 && var_i(e, in, "sets") == 2);  // at once, no osk_script_run
    CHECK(var_i(e, in, "slow_v") == 0);
    osk_script_run(e.vm, 0.f, 0, 0);
    CHECK(var_i(e, in, "slow_v") == 0);
    osk_script_run(e.vm, 1.5f, 0, 0);
    CHECK(var_i(e, in, "slow_v") == 56);  // a Set that waits goes on as any thread
    osk_script_reinit_object(e.vm, 0x2000, 0);
    CHECK(var_i(e, in, "limit_v") == 0);
    osk_script_reapply_bound(e.vm, bind.data(), 0x2000);
    CHECK(var_i(e, in, "limit_v") == 34);
    osk_script_run(e.vm, 1.5f, 0, 0);
    auto over = bindings(e, 1, 500, 0);
    osk_script_reapply_bound(e.vm, over.data(), 0x2000);
    CHECK(var_i(e, in, "limit_v") == 1);  // the function's own rule
    osk_script_run(e.vm, 1.5f, 0, 0);
    Env e2;  // all 8 threads waiting
    CHECK(setup(e2));
    const OskScriptInst busy = osk_script_instance_create(e2.vm, 0x3000, 0, nm(e2, "TestScript"));
    while (osk_script_call(e2.vm, busy, nm(e2, "Latent"), nullptr, 0)) {}
    osk_script_run(e2.vm, 0.f, 0, 0);
    auto bind2 = bindings(e2, 12, 34, 56);
    CHECK(osk_script_attach_reference(e2.vm, bind2.data(), 0x2000, 0x1000) == 2);
    const OskScriptInst in2 = osk_script_instance_find(e2.vm, 0x2000, 0, nm(e2, "ChildScript"));
    CHECK(in2 && var_i(e2, in2, "limit_v") == 34 && var_i(e2, in2, "slow_v") == 56);  // the spare thread does not wait
    OskScriptStats st;
    osk_script_stats(e.vm, &st);
    CHECK(st.errors == 0);
    osk_script_stats(e2.vm, &st);
    CHECK(st.errors == 0);
}

// Using None is the engine's error only when the data did not say None: a property nobody fills and no function writes, and
// a cast to a script the object does not have, fail in the original game too and are counted apart.
static void test_none_from_data() {
    Env e;
    CHECK(setup(e));
    if (!e.vm) return;
    const OskScriptInst in = osk_script_instance_create(e.vm, 0x5000, 0, nm(e, "NoneScript"));
    const OskScriptInst other = osk_script_instance_create(e.vm, 0x5001, 0, nm(e, "NoneScript"));
    CHECK(in && other);
    auto use = [&](const char *fn, const OskScriptValue *a, u32 n, u32 &errors, u32 &defects) {
        OskScriptStats b, c;
        osk_script_stats(e.vm, &b);
        CHECK(osk_script_call(e.vm, in, nm(e, fn), a, n));
        osk_script_run(e.vm, 0.f, 0, 0);
        osk_script_stats(e.vm, &c);
        errors = (u32)(c.errors - b.errors), defects = (u32)(c.script_defects - b.script_defects);
    };
    u32 err = 0, def = 0;
    use("UseUnset", nullptr, 0, err, def);
    CHECK(err == 0 && def == 1);
    use("UseFilled", nullptr, 0, err, def);
    CHECK(err == 1 && def == 0);
    use("Clear", nullptr, 0, err, def);
    use("UseFilled", nullptr, 0, err, def);
    CHECK(err == 1 && def == 0);
    const OskScriptValue ref = osk_script_obj(0x5001, 0);
    use("UseCast", &ref, 1, err, def);
    CHECK(err == 0 && def == 1);
}

// New threads begin in the order they were made, whatever object they are on and wherever the scheduler's turn is.
static void test_start_order() {
    Env e;
    CHECK(setup(e));
    if (!e.vm) return;
    OskScriptInst in[3];
    for (u32 i = 0; i < 3; i++) in[i] = osk_script_instance_create(e.vm, 0x6000 + i, 0, nm(e, "NoneScript"));
    osk_script_run(e.vm, 0.f, 0, 0);
    for (u32 round = 0; round < 12; round++) {
        e.reports.clear();
        const u32 n = 2 + round % 5;
        for (u32 i = 0; i < n; i++) {
            const OskScriptValue v = osk_script_int((s32)i);
            CHECK(osk_script_call(e.vm, in[(round + i * 2) % 3], nm(e, "Say"), &v, 1));
        }
        osk_script_run(e.vm, 0.f, 0, 0);
        CHECK(e.reports.size() == n);
        for (u32 i = 0; i < e.reports.size(); i++) CHECK(e.reports[i] == (s32)i);
    }
}

int main() {
    test_reader();
    Env e;
    if (!setup(e)) { std::printf("setup failed\n"); return 1; }
    test_compiler(e);
    test_vm(e);
    test_q8(e);
    test_gc(e);
    test_threads(e);
    test_parity(e);
    test_async_classes();
    test_stage_order();
    test_many_instances();
    test_many_timers();
    test_use_waits_for_load();
    test_long_events();
    test_bound_setters();
    test_none_from_data();
    test_start_order();
    test_audit_fixes();
    test_timers_and_clocks();
    bench(e);
    if (g_fail) { std::printf("%d failures\n", g_fail); return 1; }
    std::printf("script tests OK\n");
    return 0;
}
