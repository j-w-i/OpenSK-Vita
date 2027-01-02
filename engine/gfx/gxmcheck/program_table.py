#!/usr/bin/env python3
"""What every shader program reads, as a text table for the SceGxm checker (engine/gfx/gxmcheck).

  program_table.py --cg engine/shaders --out table.txt                from our Cg sources (no Sony tool needed)
  program_table.py --cg engine/shaders --gxp DIR --out table.txt      from the compiled programs of a Vita build
                   (build/vita/engine/shaders/gxp): exact registers, offsets and what the compiler threw away. The Cg
                   sources still give the varyings.
  program_table.py --cg engine/shaders --gxp DIR --compare            how far the first way is from the second

Table, one program after another ('#' starts a comment):
  program NAME v|f bytes=N default=WORDS discard=0|1
  attr NAME reg=N comps=N                      vertex attribute
  uniform NAME buffer=N offset=WORDS type=f32|f16|... comps=N array=N rows=HEXMASK
                                               buffer 14 = the default uniform buffer, 0..13 = BUFFER[n]; rows = which
                                               array entries are read (bit 63 stands for every later one too)
  sampler NAME unit=N cube=0|1
  out SEMANTIC / in SEMANTIC                   varyings a vertex program writes / a fragment program reads
"""
import argparse
import concurrent.futures
import glob
import os
import re
import struct
import subprocess
import sys

DEFAULT_BUFFER = 14
TYPES = ["f32", "f16", "c10", "u32", "s32", "u16", "s16", "u8", "s8", "aggregate"]
TOKEN = re.compile(r"[A-Za-z_]\w*|(?:\d+\.?\d*|\.\d+)(?:[eE][-+]?\d+)?[fhx]?|[-+*/%<>=!&|^]=|&&|\|\||\+\+|--|<<|>>|\S")
QUALIFIERS = {"uniform", "in", "out", "inout", "const", "static", "varying", "inline", "__regformat", "unsigned"}


class Param:
    def __init__(self):
        self.name = self.type = self.semantic = ""
        self.quals = set()
        self.dims = []


def base_type(t):
    """('float4x4') -> (type name, components per row, rows)"""
    m = re.fullmatch(r"(float|half|fixed|int|bool|char)(\d)?(?:x(\d))?", t)
    if not m:
        return None
    name = {"float": "f32", "half": "f16", "fixed": "c10", "int": "s32", "bool": "s32", "char": "u8"}[m.group(1)]
    if m.group(3):
        return name, int(m.group(3)), int(m.group(2))
    return name, int(m.group(2) or 1), 1


def const_int(tokens):
    text = "".join(tokens)
    if not re.fullmatch(r"[\d+*/()\-]+", text):
        raise ValueError("array size " + text)
    return int(eval(text.replace("/", "//"), {"__builtins__": {}}))  # digits and + - * / ( ) only


def split_commas(tokens):
    out, depth, cur = [], 0, []
    for t in tokens:
        if t in "([{":
            depth += 1
        elif t in ")]}":
            depth -= 1
        if t == "," and depth == 0:
            out.append(cur)
            cur = []
        else:
            cur.append(t)
    if cur:
        out.append(cur)
    return out


def parse_param(tokens):
    p = Param()
    i = 0
    while i < len(tokens) and tokens[i] in QUALIFIERS:
        p.quals.add(tokens[i])
        i += 1
    p.type, p.name = tokens[i], tokens[i + 1]
    i += 2
    while i < len(tokens) and tokens[i] == "[":
        j = tokens.index("]", i)
        p.dims.append(const_int(tokens[i + 1:j]))
        i = j + 1
    if i < len(tokens) and tokens[i] == ":":
        p.semantic = "".join(tokens[i + 1:])
    return p


class Function:
    def __init__(self, name, params, semantic, body):
        self.name, self.params, self.semantic, self.body = name, params, semantic, body


def match(tokens, i, close):
    """index of the bracket that closes tokens[i]"""
    open_ = tokens[i]
    depth = 0
    while True:
        if tokens[i] == open_:
            depth += 1
        elif tokens[i] == close:
            depth -= 1
            if depth == 0:
                return i
        i += 1


def parse_file(text):
    tokens = TOKEN.findall(text)
    globals_, functions = [], {}
    i = 0
    while i < len(tokens):
        if tokens[i] == ";":
            i += 1
            continue
        j = i
        while tokens[j] not in ";({=":
            j += 1
        if tokens[j] == "(" and tokens[j - 1] != "BUFFER":  # a function
            end = match(tokens, j, ")")
            k, sem = end + 1, ""
            while tokens[k] not in "{;":
                sem += tokens[k] if tokens[k] != ":" else ""
                k += 1
            if tokens[k] == ";":
                i = k + 1
                continue
            stop = match(tokens, k, "}")
            params = [parse_param(p) for p in split_commas(tokens[j + 1:end]) if p != ["void"]]
            functions[tokens[j - 1]] = Function(tokens[j - 1], params, sem, tokens[k + 1:stop])
            i = stop + 1
            continue
        j = i
        while tokens[j] != ";":
            j = match(tokens, j, "}") + 1 if tokens[j] == "{" else j + 1
        decl = tokens[i:j]
        if "uniform" in decl:
            globals_.append(parse_param(decl[:decl.index("=")] if "=" in decl else decl))
        i = j + 1
    return globals_, functions


# --- which inputs reach an output -------------------------------------------------------------------------------------

ASSIGN = {"=", "+=", "-=", "*=", "/="}


def statements(tokens):
    """Flat list of ('expr', tokens) and ('cond', tokens, inner statements) of a function body."""
    out, i = [], 0
    while i < len(tokens):
        t = tokens[i]
        if t == ";":
            i += 1
        elif t == "{":
            j = match(tokens, i, "}")
            out += statements(tokens[i + 1:j])
            i = j + 1
        elif t in ("if", "for", "while"):
            j = match(tokens, i + 1, ")")
            head = tokens[i + 2:j]
            k = j + 1
            end = statement_end(tokens, k)
            inner = statements(tokens[k:end])
            i = end
            if t == "if" and i < len(tokens) and tokens[i] == "else":
                end = statement_end(tokens, i + 1)
                inner += statements(tokens[i + 1:end])
                i = end
            out.append(("cond", head, inner))
        else:
            j = i
            depth = 0
            while j < len(tokens) and not (tokens[j] == ";" and depth == 0):
                depth += (tokens[j] in "([{") - (tokens[j] in ")]}")
                j += 1
            out.append(("expr", tokens[i:j]))
            i = j + 1
    return out


def statement_end(tokens, i):
    if tokens[i] == "{":
        return match(tokens, i, "}") + 1
    if tokens[i] in ("if", "for", "while"):
        end = statement_end(tokens, match(tokens, i + 1, ")") + 1)
        if tokens[i] == "if" and end < len(tokens) and tokens[end] == "else":
            end = statement_end(tokens, end + 1)
        return end
    depth = 0
    while not (tokens[i] == ";" and depth == 0):
        depth += (tokens[i] in "([{") - (tokens[i] in ")]}")
        i += 1
    return i + 1


def names(tokens):
    """identifiers that are not a member after a dot"""
    return {t for i, t in enumerate(tokens) if re.match(r"[A-Za-z_]", t) and not (i and tokens[i - 1] == ".")}


class Reach:
    """Backwards from the outputs: the names whose value can change what the program gives out. A whole variable at a
    time, no paths: what is left out is surely unread, what is kept may still be thrown away by the compiler."""

    def __init__(self, functions, globals_):
        self.f, self.memo = functions, {}
        self.globals = {g.name for g in globals_}

    def summary(self, name):
        """per output ('' = the return value): the parameter positions and globals it depends on"""
        if name in self.memo:
            return self.memo[name]
        fn = self.f[name]
        self.memo[name] = {}
        outs = [p.name for p in fn.params if p.quals & {"out", "inout"}]
        res = {}
        index = {p.name: i for i, p in enumerate(fn.params)}
        for o in [""] + outs:
            live = self.live(fn, {o})
            keep = {index[n] for n in live if n in index and "out" not in fn.params[index[n]].quals}
            res[o] = (keep, live & self.globals - set(index))
        self.memo[name] = res
        return res

    def deps(self, tokens):
        """names an expression reads, looking into calls of our own functions"""
        out, i = set(), 0
        while i < len(tokens):
            t = tokens[i]
            if t in self.f and i + 1 < len(tokens) and tokens[i + 1] == "(":
                end = match(tokens, i + 1, ")")
                args = split_commas(tokens[i + 2:end])
                keep, glob_ = self.summary(t).get("", (set(), set()))
                for k in keep:
                    if k < len(args):
                        out |= self.deps(args[k])
                out |= glob_
                i = end + 1
                continue
            if re.match(r"[A-Za-z_]", t) and not (i and tokens[i - 1] == "."):
                out.add(t)
            i += 1
        return out

    def calls_with_outputs(self, tokens):
        for i, t in enumerate(tokens):
            if t in self.f and i + 1 < len(tokens) and tokens[i + 1] == "(":
                end = match(tokens, i + 1, ")")
                fn, args = self.f[t], split_commas(tokens[i + 2:end])
                for p, a in zip(fn.params, args):
                    if p.quals & {"out", "inout"}:
                        yield t, p.name, a, args

    def live(self, fn, wanted):
        live = set(wanted)
        stmts = statements(fn.body)
        while True:
            before = len(live)
            self.walk(stmts, live, set())
            if len(live) == before:
                return live

    def walk(self, stmts, live, cond):
        for s in reversed(stmts):
            if s[0] == "cond":
                head = set()
                parts = " ".join(s[1]).split(" ; ")
                for part in parts:
                    self.expr(part.split(), live, cond)
                head = self.deps(parts[1].split() if len(parts) == 3 else s[1])
                before = set(live)
                had = self.effect(s[2], live)
                self.walk(s[2], live, cond | head)
                if live != before or had:
                    live |= head
            else:
                self.expr(s[1], live, cond)

    def effect(self, stmts, live):
        """does a branch do anything that counts?"""
        for s in stmts:
            if s[0] == "cond":
                if self.effect(s[2], live):
                    return True
            elif "discard" in s[1] or ("return" in s[1] and "" in live) or self.targets(s[1]) & live:
                return True
        return False

    @staticmethod
    def targets(tokens):
        out = set()
        for part in split_commas(tokens):
            for i, t in enumerate(part):
                if t in ASSIGN:
                    lhs = part[:i]
                    if "[" in lhs:
                        lhs = lhs[:lhs.index("[")]
                    ids = [x for j, x in enumerate(lhs) if re.match(r"[A-Za-z_]", x) and not (j and lhs[j - 1] == ".")]
                    if ids:
                        out.add(ids[-1])
                    break
        return out

    def expr(self, tokens, live, cond):
        if not tokens:
            return
        if tokens[0] == "return":
            if "" in live:
                live |= self.deps(tokens[1:]) | cond
            return
        if tokens[0] == "discard":
            live |= cond
            return
        for part in split_commas(tokens):
            for i, t in enumerate(part):
                if t in ASSIGN:
                    if self.targets(part) & live:
                        live |= self.deps(part[i + 1:]) | cond
                        if "[" in part[:i]:
                            live |= self.deps(part[part.index("["):i])
                    break
        for f, out, arg, args in self.calls_with_outputs(tokens):
            if names(arg) & live:
                keep, glob_ = self.summary(f)[out]
                live |= glob_ | cond
                for k in keep:
                    if k < len(args):
                        live |= self.deps(args[k])


# --- a program from its Cg source --------------------------------------------------------------------------------------

class Program:
    def __init__(self, name):
        self.name, self.stage = name, name[-1]
        self.bytes = 0
        self.default = 0
        self.discard = 0
        self.attrs, self.uniforms, self.samplers, self.varyings = [], [], [], []


def rows_read(fn_bodies, name):
    """mask of the array entries the program names (0 = none by itself), None when an index is not a constant"""
    mask = 0
    for body in fn_bodies:
        for i, t in enumerate(body):
            if t != name or (i and body[i - 1] == "."):
                continue
            if i + 1 >= len(body) or body[i + 1] != "[":
                continue  # handed to a function: seen there under the parameter's name
            try:
                k = const_int(body[i + 2:match(body, i + 1, "]")])
            except (ValueError, SyntaxError):
                return None
            mask |= 1 << min(k, 63)
    return mask


def all_rows(count):
    return (1 << min(count, 64)) - 1


def edge_twin(path):
    """the twin with the light of furs, wings and ice that engine/shaders/CMakeLists.txt makes of a skinned program, or None"""
    name = os.path.splitext(os.path.basename(path))[0]
    if re.match("lit(nm)?_skin_", name) and not re.search("_(hair|msn|ss|tint|eye|nosun|b1|b4|b4w2)_", name):
        return re.sub("(_b24)?_v$", r"_edge\1_v", name)


def from_cg(path, cc, defines, name=None):
    name = name or os.path.splitext(os.path.basename(path))[0]
    text = subprocess.run(cc + ["-E", "-P", "-x", "c", "-w", "-I", os.path.dirname(path)] + defines + [path],
                          check=True, capture_output=True, text=True).stdout
    globals_, functions = parse_file(text)
    p = Program(name)
    main = functions["main"]
    reach = Reach(functions, globals_)
    outs = {q.name for q in main.params if q.quals & {"out", "inout"}} | {""}
    if p.stage == "v":
        p.varyings = sorted(q.semantic for q in main.params if q.quals & {"out", "inout"} and q.semantic != "POSITION")
    live = reach.live(main, outs)
    used, todo = set(), ["main"]
    while todo:
        f = todo.pop()
        if f not in used:
            used.add(f)
            todo += [t for t in functions[f].body if t in functions]
    bodies = [functions[f].body for f in used]
    p.discard = int(any("discard" in b for b in bodies))
    reg = words = 0
    # psp2cgc lays the default buffer out in this order: arrays with a computed index last, 4-vectors on even words
    order = sorted(globals_ + main.params, key=lambda q: bool(q.dims) and "BUFFER" not in q.semantic and
                   rows_read(bodies, q.name) is None)
    for q in order:
        if q.quals & {"out"} or q.name not in live:
            continue
        if q.type.startswith("sampler"):
            unit = re.search(r"TEXUNIT(\d+)", q.semantic)
            p.samplers.append((q.name, int(unit.group(1)) if unit else len(p.samplers), int("CUBE" in q.type)))
            continue
        t, comps, rows = base_type(q.type)
        if "uniform" not in q.quals:
            if p.stage == "v":
                p.attrs.append((q.name, reg, 4))  # the compiler rounds up to whole registers
                reg += 4
            elif q.semantic not in ("WPOS", "FACE", "FRAGCOLOR"):
                p.varyings.append(q.semantic)
            continue
        array = q.dims[0] if q.dims else (rows if rows > 1 else 1)
        buf = re.search(r"BUFFER\[(\d+)\]", q.semantic)
        mask = (rows_read(bodies, q.name) if q.dims else 0) or all_rows(array)
        if buf:
            p.uniforms.append((q.name, int(buf.group(1)), 0, t, comps, array, mask))
        else:
            size = comps * array if t in ("f32", "s32") else (comps * array + 1) // 2
            if comps > 1 or array > 1:
                words = (words + 1) & ~1
            p.uniforms.append((q.name, DEFAULT_BUFFER, words, t, comps, array, mask))
            words += size
    p.default = (words + 1) & ~1
    p.bytes = len(text)
    return p


# --- a program from its compiled form (the parameter table of a GXP) ----------------------------------------------------

def from_gxp(path):
    d = open(path, "rb").read()
    if d[:4] != b"GXP\0":
        raise SystemExit(path + ": not a GXP")
    p = Program(os.path.splitext(os.path.basename(path))[0])
    p.bytes, = struct.unpack_from("<I", d, 0x08)
    flags, = struct.unpack_from("<I", d, 0x14)
    p.discard = (flags >> 3) & 1
    count, off = struct.unpack_from("<II", d, 0x24)
    p.default, = struct.unpack_from("<I", d, 0x64)
    for i in range(count):
        at = 0x28 + off + i * 16
        name_off, info, _semantic, array, resource = struct.unpack_from("<iHHIi", d, at)
        end = d.index(b"\0", at + name_off)
        name = d[at + name_off:end].decode()
        category, type_, comps, container = info & 15, (info >> 4) & 15, (info >> 8) & 15, (info >> 12) & 15
        if category == 0:
            p.attrs.append((name, resource, comps))
        elif category == 1:
            n = max(array, 1)
            p.uniforms.append((name, container, resource, TYPES[type_], comps, n, all_rows(n)))
        elif category == 2:
            p.samplers.append((name, resource, 0))
    return p


def merge(cg, gxp):
    """the compiled program's parameters; varyings, array rows and cube samplers from the source"""
    rows = {u[0]: u[6] for u in cg.uniforms}
    cube = {s[0]: s[2] for s in cg.samplers}
    gxp.uniforms = [u[:6] + (rows.get(u[0], u[6]) & all_rows(u[5]) or u[6],) for u in gxp.uniforms]
    gxp.samplers = [(n, unit, cube.get(n, 0)) for n, unit, _ in gxp.samplers]
    gxp.varyings = cg.varyings
    return gxp


def write(programs, source):
    out = ["# What every shader program reads (engine/gfx/gxmcheck/program_table.py, from %s)" % source]
    for p in programs:
        out.append("program %s %s bytes=%d default=%d discard=%d" % (p.name, p.stage, p.bytes, p.default, p.discard))
        out += ["attr %s reg=%d comps=%d" % a for a in p.attrs]
        out += ["uniform %s buffer=%d offset=%d type=%s comps=%d array=%d rows=%x" % u for u in p.uniforms]
        out += ["sampler %s unit=%d cube=%d" % s for s in p.samplers]
        out += ["%s %s" % ("out" if p.stage == "v" else "in", v) for v in p.varyings]
    return "\n".join(out) + "\n"


def write_c(path, text):
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("/* generated by engine/gfx/gxmcheck/program_table.py */\nconst char *const gxc_program_table[] = {\n")
        for line in text.splitlines():
            if line and line[0] != "#":
                f.write('"%s",\n' % line.replace("\\", "\\\\").replace('"', '\\"'))
        f.write("0};\n")


def compare(cg, gxp):
    """lines on which the two ways differ in what a program reads"""
    out = []
    for name in sorted(cg):
        if name not in gxp:
            out.append(name + ": not compiled")
            continue
        a, b = cg[name], gxp[name]
        for what, x, y in (("attr", {(n, c) for n, _, c in a.attrs}, {(n, c) for n, _, c in b.attrs}),
                           ("uniform", {(u[0], u[1], u[2], u[3], u[4], u[5]) for u in a.uniforms},
                            {(u[0], u[1], u[2], u[3], u[4], u[5]) for u in b.uniforms}),
                           ("sampler", {s[:2] for s in a.samplers}, {s[:2] for s in b.samplers}),
                           ("discard", {a.discard}, {b.discard}), ("default", {a.default}, {b.default})):
            if x != y:
                out.append("%s: %s only in Cg %s, only compiled %s" % (name, what, sorted(x - y), sorted(y - x)))
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--cg", required=True, help="folder of the Cg sources")
    ap.add_argument("--gxp", help="folder of the compiled programs")
    ap.add_argument("--out", help="the table")
    ap.add_argument("--c", help="C file holding a table, for the build: made from --table, or from the Cg sources")
    ap.add_argument("--table", help="an existing table (only with --c)")
    ap.add_argument("--cc", default="cc", help="C compiler, for its preprocessor")
    ap.add_argument("--many-lights", action="store_true", help="as built with OSK_MANY_LIGHTS")
    ap.add_argument("--compare", action="store_true")
    a = ap.parse_args()
    if a.c and a.table:
        write_c(a.c, open(a.table, encoding="utf-8").read())
        return
    files = sorted(glob.glob(os.path.join(a.cg, "*_v.cg")) + glob.glob(os.path.join(a.cg, "*_f.cg")))
    if not files:
        raise SystemExit("no Cg programs in " + a.cg)
    defines = ["-DOSK_MANY_LIGHTS=1"] if a.many_lights else []
    with concurrent.futures.ThreadPoolExecutor(8) as pool:
        cg = {p.name: p for p in pool.map(lambda f: from_cg(f, [a.cc], defines), files)}
        edge = [f for f in files if edge_twin(f)]
        cg.update({p.name: p for p in pool.map(lambda f: from_cg(f, [a.cc], defines + ["-DOSK_EDGE=1"], edge_twin(f)), edge)})
    source = "the Cg sources"
    programs = [cg[n] for n in sorted(cg)]
    if a.gxp:
        gxp = {os.path.basename(f)[:-4]: from_gxp(f) for f in glob.glob(os.path.join(a.gxp, "*.gxp"))}
        if a.compare:
            lines = compare(cg, gxp)
            print("\n".join(lines))
            print("%d programs, %d differences" % (len(cg), len(lines)))
            return
        missing = sorted(set(cg) - set(gxp))
        if missing:
            raise SystemExit("not compiled: " + " ".join(missing))
        source = "the compiled programs"
        programs = [merge(cg[n], gxp[n]) for n in sorted(cg)]
    text = write(programs, source)
    if a.c:
        write_c(a.c, text)
    elif a.out:
        with open(a.out, "w", encoding="utf-8", newline="\n") as f:
            f.write(text)
    else:
        sys.stdout.write(text)


if __name__ == "__main__":
    main()
