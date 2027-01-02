#!/usr/bin/env python3
"""Packs a trophy set into the TROPHY.TRP the PlayStation Vita reads (unsigned: a homebrew's set, for NoTrpDrm).

build(comm_id, version, title, detail, trophies, texts, icon, icons) -> bytes
  trophies: [(grade 'P' 'G' 'S' 'B', counts)], the platinum first; counts: the platinum asks for it
  texts:    {language or None: [(name, detail)]}, None = for every language that has no file of its own
  title, detail: {language or None: str}
"""
import hashlib
import struct
from xml.sax.saxutils import escape

MAGIC, VERSION, ENTRY = 0xDCA24D00, 2, 64
SIGNATURE = '<!--Sce-Np-Trophy-Signature: ' + 'x' * 320 + '-->'
# The Vita's numbers (SceSystemParamLang). English, 1 and 18, is what TROP.SFM holds.
LANGUAGES = {'ja': 0, 'fr': 2, 'es': 3, 'de': 4, 'it': 5, 'nl': 6, 'pt': 7, 'ru': 8, 'ko': 9, 'zh-t': 10, 'zh-s': 11, 'fi': 12,
             'sv': 13, 'da': 14, 'no': 15, 'pl': 16, 'pt-br': 17, 'tr': 19}


def sfm(comm_id, version, trophies, head=None, texts=None):
    out = [SIGNATURE, '<trophyconf version="1.1" platform="psp2" policy="%s">' % ('large' if trophies[0][0] == 'P' else 'small'),
           f' <npcommid>{comm_id}_00</npcommid>', f' <trophyset-version>{version}</trophyset-version>',
           ' <parental-level license-area="default">0</parental-level>']
    if head:
        out += [f' <title-name>{escape(head[0])}</title-name>', f' <title-detail>{escape(head[1])}</title-detail>']
    for i, (grade, counts) in enumerate(trophies):
        tag = f' <trophy id="{i:03d}" hidden="no" ttype="{grade}" pid="{"000" if counts and grade != "P" and trophies[0][0] == "P" else "-1"}"'
        if texts:
            out += [tag + '>', f'  <name>{escape(texts[i][0])}</name>', f'  <detail>{escape(texts[i][1])}</detail>', ' </trophy>']
        else:
            out.append(tag + '/>')
    return ('\n'.join(out) + '\n</trophyconf>\n').encode('utf-8')


def pack(files):
    at = 64 + ENTRY * len(files)
    table = body = b''
    for name, data in files:
        body += b'\0' * (-len(body) % 16)
        table += name.encode().ljust(32, b'\0') + struct.pack('>QQI', at + len(body), len(data), 0).ljust(32, b'\0')
        body += data
    body += b'\0' * (-len(body) % 16)
    head = struct.pack('>IIQIII', MAGIC, VERSION, at + len(body), len(files), ENTRY, 0)
    rest = b'\0' * 16 + table + body
    return head + hashlib.sha1(head + b'\0' * 20 + rest).digest() + rest


def build(comm_id, version, title, detail, trophies, texts, icon, icons):
    assert len(comm_id) == 9 and len(trophies) == len(icons) <= 128
    files = [('TROPCONF.SFM', sfm(comm_id, version, trophies))]
    for lang in [None] + sorted((l for l in texts if l), key=LANGUAGES.get):
        assert len(texts[lang]) == len(trophies), lang
        head = (title.get(lang, title[None]), detail.get(lang, detail[None]))
        files.append(('TROP.SFM' if lang is None else 'TROP_%02d.SFM' % LANGUAGES[lang], sfm(comm_id, version, trophies, head, texts[lang])))
    files.append(('ICON0.PNG', icon))
    files += [('TROP%03d.PNG' % i, png) for i, png in enumerate(icons)]
    return pack(files)
