#!/usr/bin/env python3
"""quest_list.py [Skyrim.esm] [--all]: every quest with objectives, and how it starts.

Prints a tab separated table: editor id, form id, DNAM type, objectives, stages, area, start. `start` is any of:
  game          start game enabled
  event XXXX    a story event of that type starts it (its story manager nodes are counted)
  info N / quest N / scene N / ref N / base N / effect N / pack N    records whose scripts have the quest as a property
Without --all the main quest, guilds, civil war and Daedric quests are left out."""
import collections
import os
import re
import struct
import sys
import zlib

OTHER = re.compile(r'^(MQ|C0\d|CR\d|TG|DB|MG|CW|DA\d|FreeformCollege|Companions|DarkBrotherhood)', re.I)
AREAS = [('MS', 'side'), ('dun', 'dungeon'), ('Favor', 'favour'), ('Freeform', 'freeform'), ('BQ', 'bounty'), ('T0', 'temple'),
         ('Relationship', 'marriage'), ('House', 'house'), ('Tutorial', 'tutorial'), ('BardSongs', 'bards'), ('WE', 'encounter')]


def subrecords(b):
    o, big = 0, 0
    while o + 6 <= len(b):
        k, n = b[o:o + 4], struct.unpack_from('<H', b, o + 4)[0]
        if k == b'XXXX':
            big = struct.unpack_from('<I', b, o + 6)[0]
            o += 6 + n
            continue
        n, big = big or n, 0
        yield k, b[o + 6:o + 6 + n]
        o += 6 + n


def records(d):
    stack, o = [], 0
    while o < len(d):
        t, s = d[o:o + 4], struct.unpack_from('<I', d, o + 4)[0]
        if t == b'GRUP':
            o += 24
            continue
        fl, fid = struct.unpack_from('<II', d, o + 8)
        b = d[o + 24:o + 24 + s]
        if fl & 0x40000:
            b = zlib.decompress(b[4:])
        yield t, fid, b
        o += 24 + s


def main():
    args = [a for a in sys.argv[1:] if a != '--all']
    esm = args[0] if args else os.path.expanduser('~/Library/Application Support/Steam/steamapps/common/Skyrim/Data/Skyrim.esm')
    d = open(esm, 'rb').read()
    quests, vmads, nodes = {}, [], collections.Counter()
    kind = {b'INFO': 'info', b'QUST': 'quest', b'SCEN': 'scene', b'REFR': 'ref', b'ACHR': 'ref', b'MGEF': 'effect', b'PACK': 'pack'}
    for t, fid, b in records(d):
        if t in (b'NAVM', b'LAND', b'NAVI', b'STAT', b'TREE'):
            continue
        if t == b'QUST':
            q = dict(id='', flags=0, type=0, event='', obj=0, stages=0)
            for k, v in subrecords(b):
                if k == b'EDID': q['id'] = v.rstrip(b'\0').decode('latin1')
                elif k == b'DNAM': q['flags'], q['type'] = struct.unpack_from('<H', v)[0], struct.unpack_from('<I', v, 8)[0]
                elif k == b'ENAM': q['event'] = v.decode('latin1')
                elif k == b'QOBJ': q['obj'] += 1
                elif k == b'INDX': q['stages'] += 1
            quests[fid] = q
        elif t == b'SMQN':
            for k, v in subrecords(b):
                if k == b'NNAM': nodes[struct.unpack('<I', v)[0]] += 1
        for k, v in subrecords(b):
            if k == b'VMAD': vmads.append((kind.get(t, 'base'), fid, v))
    users = collections.defaultdict(collections.Counter)
    want = {f: q for f, q in quests.items() if q['obj']}
    pat = re.compile(b'(?=(' + b'|'.join(re.escape(struct.pack('<I', f)) for f in want) + b'))', re.S)
    for k, fid, v in vmads:
        for f in {struct.unpack('<I', m.group(1))[0] for m in pat.finditer(v)}:
            if f != fid: users[f][k] += 1
    print('quest\tform\ttype\tobjectives\tstages\tarea\tstart')
    for f, q in sorted(want.items(), key=lambda x: x[1]['id'].lower()):
        if '--all' not in sys.argv and OTHER.match(q['id']):
            continue
        start = (['game'] if q['flags'] & 1 else []) + (['event %s x%d' % (q['event'], nodes[f])] if q['event'] else [])
        start += ['%s %d' % x for x in users[f].most_common()]
        area = next((a for p, a in AREAS if q['id'].startswith(p)), 'other')
        print('\t'.join(map(str, (q['id'], '%08x' % f, q['type'], q['obj'], q['stages'], area, ', '.join(start) or 'nobody'))))


if __name__ == '__main__':
    main()
