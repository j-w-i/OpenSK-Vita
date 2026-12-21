#!/usr/bin/env python3
"""Count how often vanilla data uses each script native, script event, condition function and actor value.

  parity_usage.py DATA_DIR OUT_DIR

Reads every .pex of the BSAs and every record of Skyrim.esm and Update.esm. A call is counted for the class that really
declares the native (the static type of the object, then its parents). "live" counts leave out scripts nothing in the
masters attaches (directly, as a parent, or as the type of a call or property). Writes natives.tsv, events.tsv,
conditions.tsv, avs.tsv.
"""
import collections, os, struct, sys, zlib

NARG = [0,3,3,3,3,3,3,3,3,3,2,2,2,2,2,3,3,3,3,3,1,2,2,3,2,3,1,3,3,3,2,2,3,3,4,4]


def bsa_files(path, ext):
    d = open(path, 'rb').read()
    ver, off, fl, nfold, nfile, lfold, lfile, _ = struct.unpack_from('<8I', d, 4)
    folds = [struct.unpack_from('<QII', d, off + i * 16) for i in range(nfold)]
    recs = []
    p = off + nfold * 16
    for _, cnt, _ in folds:
        n = d[p]; folder = d[p + 1:p + n].decode('latin1'); p += 1 + n
        for _ in range(cnt):
            _, size, foff = struct.unpack_from('<QII', d, p); p += 16
            recs.append((folder, size, foff))
    names = d[p:p + lfile].split(b'\0')
    for (folder, size, foff), nm in zip(recs, names):
        nm = nm.decode('latin1')
        if not nm.lower().endswith(ext): continue
        comp = bool(fl & 4) ^ bool(size & 0x40000000)
        size &= 0x3FFFFFFF
        if fl & 0x100:
            n = d[foff]; foff += 1 + n; size -= 1 + n
        b = d[foff:foff + size]
        yield folder + '\\' + nm, zlib.decompress(b[4:]) if comp else b


class R:
    def __init__(s, b): s.b = b; s.o = 0
    def f(s, fmt):
        v = struct.unpack_from('>' + fmt, s.b, s.o); s.o += struct.calcsize('>' + fmt)
        return v[0] if len(v) == 1 else v
    def st(s): n = s.f('H'); r = s.b[s.o:s.o + n].decode('latin1'); s.o += n; return r


def pex(b):
    r = R(b)
    if r.f('I') != 0xFA57C0DE: return []
    r.f('BBHQ'); r.st(); r.st(); r.st()
    S = [r.st() for _ in range(r.f('H'))]
    if r.f('B'):
        r.f('Q')
        for _ in range(r.f('H')):
            r.f('HHHB'); n = r.f('H'); r.o += 2 * n
    for _ in range(r.f('H')): r.f('HB')
    s = lambda: S[r.f('H')]
    def var():
        t = r.f('B')
        return (t, None if t == 0 else s() if t in (1, 2) else r.f('i') if t == 3 else r.f('f') if t == 4 else r.f('B'))
    def func(name):
        ret = s(); s(); r.f('I'); fl = r.f('B')
        par = [(s(), s()) for _ in range(r.f('H'))]
        loc = [(s(), s()) for _ in range(r.f('H'))]
        ins = []
        for _ in range(r.f('H')):
            op = r.f('B'); a = [var() for _ in range(NARG[op])]
            if op in (23, 24, 25): a += [var() for _ in range(var()[1])]
            ins.append((op, a))
        return dict(name=name, ret=ret, flags=fl, types={n.lower(): t for n, t in par + loc}, npar=len(par), ins=ins)
    out = []
    for _ in range(r.f('H')):
        name = s(); r.f('I'); o = dict(name=name, parent=s(), vars={}, props={}, states={}, funcs=[])
        s(); r.f('I'); s()
        for _ in range(r.f('H')):
            n, t = s(), s(); r.f('I'); var(); o['vars'][n.lower()] = t
        for _ in range(r.f('H')):
            n, t = s(), s(); s(); r.f('I'); fl = r.f('B'); o['props'][n.lower()] = t
            if fl & 4: s()
            else:
                if fl & 1: o['funcs'].append(('', func('get ' + n)))
                if fl & 2: o['funcs'].append(('', func('set ' + n)))
        for _ in range(r.f('H')):
            st = s()
            for _ in range(r.f('H')): o['funcs'].append((st, func(s())))
        out.append(o)
    return out


def records(path):
    d = open(path, 'rb').read(); o = 0
    while o < len(d):
        typ = d[o:o + 4]; size = struct.unpack_from('<I', d, o + 4)[0]
        if typ == b'GRUP': o += 24; continue
        fl, fid = struct.unpack_from('<II', d, o + 8)
        b = d[o + 24:o + 24 + size]; o += 24 + size
        if fl & 0x40000: b = zlib.decompress(b[4:])
        subs = []; q = 0; big = 0
        while q < len(b):
            t = b[q:q + 4]; n = struct.unpack_from('<H', b, q + 4)[0]
            if t == b'XXXX': big = struct.unpack_from('<I', b, q + 6)[0]; q += 6 + n; continue
            if big: n, big = big, 0
            subs.append((t, b[q + 6:q + 6 + n])); q += 6 + n
        yield typ, fid, subs


def vmad_names(v, typ, S):
    """Every length-prefixed printable string that names a known script (good enough: names are unique)."""
    o = 0
    while o + 2 < len(v):
        n = v[o] | v[o + 1] << 8
        if 2 < n < 80 and o + 2 + n <= len(v):
            t = v[o + 2:o + 2 + n].lower()
            if t in S: yield t.decode('latin1'); o += 2 + n; continue
        o += 1


def main():
    data, out = sys.argv[1:3]; os.makedirs(out, exist_ok=True)
    cls = {}
    for bsa in ('Skyrim - Misc.bsa', 'Update.bsa'):
        for _, b in bsa_files(os.path.join(data, bsa), '.pex'):
            for o in pex(b): cls[o['name'].lower()] = o
    print(len(cls), 'scripts')
    keys = {k.encode('latin1') for k in cls}
    live = set(); conds = collections.Counter(); crec = collections.defaultdict(collections.Counter)
    cavs = collections.Counter(); mgef = collections.Counter(); cparam = collections.defaultdict(collections.Counter)
    seen = {}
    for esm in ('Skyrim.esm', 'Update.esm'):
        for typ, fid, subs in records(os.path.join(data, esm)): seen[fid] = (typ, subs)
    for fid, (typ, subs) in seen.items():
        for t, v in subs:
            if t == b'VMAD': live.update(vmad_names(v, typ, keys))
            elif t == b'CTDA' and len(v) >= 28:
                fn = struct.unpack_from('<H', v, 8)[0]; p1 = struct.unpack_from('<i', v, 12)[0]
                conds[fn] += 1; crec[fn][typ.decode()] += 1
                if fn in (14, 277, 437, 495, 640): cavs[p1] += 1
            elif t == b'DATA' and typ == b'MGEF' and len(v) >= 92:
                a, b2 = struct.unpack_from('<ii', v, 64)[1], struct.unpack_from('<i', v, 88)[0]
                for x in {a, b2}: mgef[x] += 1
    def decl(t, m):
        t = t.lower()
        while t in cls:
            for st, f in cls[t]['funcs']:
                if f['name'].lower() == m and not st: return cls[t], f
            t = cls[t]['parent'].lower()
        return None, None
    def refs(o):
        yield o['parent']
        yield from o['vars'].values(); yield from o['props'].values()
        for _, f in o['funcs']:
            for op, a in f['ins']:
                if op == 25: yield a[0][1]
    todo = list(live); used = set(live)
    while todo:
        o = cls.get(todo.pop())
        if not o: continue
        for t in refs(o):
            t = t.lower().replace('[]', '')
            if t in cls and t not in used: used.add(t); todo.append(t)
    nat = collections.defaultdict(lambda: [0, 0, set(), collections.Counter()])
    ev = collections.defaultdict(lambda: [set(), set()]); natives = {}
    engine = {k for k, o in cls.items() if any(f['flags'] & 2 for _, f in o['funcs'])}
    for k, o in cls.items():
        for st, f in o['funcs']:
            if f['flags'] & 2: natives[(o['name'], f['name'])] = 1
    evn = {f['name'].lower() for k in ('objectreference','actor','form','alias','referencealias','locationalias','quest','activemagiceffect','topicinfo','package','scene','perk') if k in cls for _, f in cls[k]['funcs'] if f['name'].lower().startswith('on')}
    avs = collections.Counter()
    for k, o in cls.items():
        isl = k in used
        def ty(f, n):
            n = n.lower()
            if n == 'self': return o['name']
            if n in f['types']: return f['types'][n]
            q = k
            while q in cls:
                if n in cls[q]['vars']: return cls[q]['vars'][n]
                q = cls[q]['parent'].lower()
            return ''
        for st, f in o['funcs']:
            if f['name'].lower() in evn or f['name'].lower().startswith('on'):
                if f['ins'] and k not in engine: ev[f['name'].lower()][0].add(k); isl and ev[f['name'].lower()][1].add(k)
            for op, a in f['ins']:
                if op == 23: m = a[0][1]; t = ty(f, a[1][1])
                elif op == 24: m = a[0][1]; t = o['parent']
                elif op == 25: m = a[1][1]; t = a[0][1]
                else: continue
                c, d = decl(t, m.lower())
                if not d or not d['flags'] & 2: continue
                e = nat[(c['name'].lower(), d['name'].lower())]
                e[0] += 1; e[1] += isl; e[2].add(k)
                e[3][' '.join(repr(x[1]) if x[0] != 1 else x[1] for x in a[3 if op != 24 else 2:])[:60]] += 1
                if 'actorvalue' in m.lower() or m.lower() in ('getav','setav','modav','forceav','damageav','restoreav','getavpercentage','getbaseav'):
                    for x in a[2:]:
                        if x[0] == 2: avs[x[1].lower()] += 1
    with open(out + '/natives.tsv', 'w') as f:
        for (c, n) in sorted(natives, key=lambda q: -nat[(q[0].lower(), q[1].lower())][1]):
            e = nat[(c.lower(), n.lower())]
            f.write(f"{c}.{n}\t{e[0]}\t{e[1]}\t{len(e[2])}\t{','.join(sorted(e[2])[:6])}\t{e[3].most_common(3)}\n")
    with open(out + '/events.tsv', 'w') as f:
        for n, (a, b) in sorted(ev.items(), key=lambda q: -len(q[1][1])): f.write(f"{n}\t{len(a)}\t{len(b)}\t{','.join(sorted(b)[:6])}\n")
    with open(out + '/conditions.tsv', 'w') as f:
        for n, c in conds.most_common(): f.write(f"{n}\t{c}\t{dict(crec[n])}\n")
    with open(out + '/avs.tsv', 'w') as f:
        for n, c in avs.most_common(): f.write(f"script\t{n}\t{c}\n")
        for n, c in cavs.most_common(): f.write(f"cond\t{n}\t{c}\n")
        for n, c in mgef.most_common(): f.write(f"mgef\t{n}\t{c}\n")
    print(len(live), 'attached,', len(used), 'live;', sum(conds.values()), 'conditions')


if __name__ == '__main__':
    main()
