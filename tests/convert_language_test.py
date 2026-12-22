#!/usr/bin/env python3
"""Exercise language detection and resume markers without game data."""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SCRIPT = ROOT / 'scripts/convert_all.py'

@unittest.skipIf(os.name == 'nt', 'the converter stubs are shell scripts')
class ConvertLanguageTest(unittest.TestCase):
    def test_detection_selection_and_resume(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            data, out, bins = root / 'Data', root / 'out', root / 'bin'
            (data / 'Strings').mkdir(parents=True)
            bins.mkdir()
            for name in ['Skyrim.esm', 'Update.esm', 'Update.bsa'] + [
                f'Skyrim - {x}.bsa' for x in ('Meshes', 'Textures', 'Animations', 'Interface', 'Misc', 'Sounds', 'Voices')
            ]:
                (data / name).write_bytes(b'x')
            (data / 'Strings' / 'skyrim_german.strings').write_bytes(b'x')
            names = set(re.findall(r'osk-[a-z0-9]+', SCRIPT.read_text())) | {'osk-view'}
            stub = bins / 'stub'
            stub.write_text('''#!/bin/bash
while [ "$#" -gt 0 ]; do
  case "$1" in --out) shift; out="$1" ;; --lang) shift; lang="$1" ;; esac
  shift
done
if [ -n "${out:-}" ]; then
  dir=$(dirname "$out")
  printf '%s' "$lang" > "$dir/records.osk"
  for f in actor_records.osk actors_meshes_needed.txt actors_static_needed.txt; do echo x > "$dir/$f"; done
fi
''')
            stub.chmod(0o755)
            for name in names:
                (bins / name).symlink_to(stub)
            cmd = [sys.executable, str(SCRIPT), '--data', str(data), '--out', str(out), '--bin', str(bins), '--only', 'records']
            def run(*extra):
                return subprocess.run(cmd + list(extra), text=True, capture_output=True, check=True).stdout
            self.assertIn('language     German', run())
            self.assertEqual((out / 'records.osk').read_text(), 'German')
            self.assertIn('@@ SKIP records', run())
            (data / 'Strings' / 'Skyrim_English.STRINGS').write_bytes(b'x')
            self.assertIn('completed stages will be rebuilt', run('--lang', 'English'))
            self.assertEqual((out / 'records.osk').read_text(), 'English')
            self.assertIn('completed stages will be rebuilt', run('--lang', 'German'))
            self.assertEqual((out / 'records.osk').read_text(), 'German')

    def make(self, root, voices, langs):
        data, bins = root / 'Data', root / 'bin'
        (data / 'Strings').mkdir(parents=True)
        bins.mkdir()
        for name in ['Skyrim.esm', 'Update.esm', 'Update.bsa'] + [
            f'Skyrim - {x}.bsa' for x in ('Meshes', 'Textures', 'Animations', 'Interface', 'Misc', 'Sounds')
        ] + voices:
            (data / name).write_bytes(b'x')
        for lang in langs:
            (data / 'Strings' / f'Skyrim_{lang}.STRINGS').write_bytes(b'x')
        # every converter appends "name arguments" to a log and writes the files its stage has to leave behind
        stub = bins / 'stub'
        stub.write_text(f'''#!/bin/bash
echo "$(basename "$0") $*" >> "{root}/calls"
tool=$(basename "$0")
while [ "$#" -gt 0 ]; do
  case "$1" in --out) shift; out="$1" ;; esac
  shift
done
if [ "$tool" = osk-audio ]; then for f in sounds music voices; do echo x > "$out/$f.osk"; done; fi
if [ "$tool" = osk-occmesh ]; then echo new > "$out"; fi
if [ "$tool" = osk-soundscape ]; then echo x > "$out/soundscape.osk"; fi
''')
        stub.chmod(0o755)
        for name in set(re.findall(r'osk-[a-z0-9]+', SCRIPT.read_text())) | {'osk-view', 'ffmpeg'}:
            (bins / name).symlink_to(stub)
        return [sys.executable, str(SCRIPT), '--data', str(data), '--out', str(root / 'out'), '--bin', str(bins), '--only', 'audio']

    def convert(self, voices, langs, *extra):
        """The stage's output and the language osk-audio was told."""
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            cmd = self.make(root, voices, langs) + list(extra)
            env = dict(os.environ, PATH=f"{root / 'bin'}{os.pathsep}{os.environ.get('PATH', '')}")  # finds the ffmpeg stub
            r = subprocess.run(cmd, text=True, capture_output=True, env=env)
            calls = (root / 'calls').read_text() if (root / 'calls').exists() else ''
            told = re.findall(r'^osk-audio .*--lang (\S+)', calls, re.M)
            return r.returncode, r.stdout + r.stderr, told

    def test_voices_follow_the_language(self):
        """Issues #6 / #7: every language's install converts, whatever its voice archive is called."""
        neutral = ['Skyrim - Voices.bsa']
        for lang in ('English', 'German', 'Spanish', 'French', 'Italian'):
            with self.subTest(lang=lang):
                code, out, told = self.convert(neutral, [lang])
                self.assertEqual((code, told), (0, [lang]), out)
        code, out, told = self.convert(['Skyrim - Voices_es0.bsa'], ['Spanish'])
        self.assertEqual((code, told), (0, ['Spanish']), out)
        code, out, told = self.convert(neutral, ['English', 'French'])
        self.assertEqual((code, told), (0, ['English']), out)
        code, out, told = self.convert(neutral, ['English', 'French'], '--lang', 'French')
        self.assertEqual((code, told), (0, ['French']), out)

    def test_upgrade_remakes_the_occluders(self):
        """v0.6.0 left occmesh at format 2; its file is made from meshes and cells that changed since."""
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            cmd = self.make(root, ['Skyrim - Voices.bsa'], ['English'])
            cmd[-1] = 'occmesh'
            out = root / 'out'
            (out / '.stages').mkdir(parents=True)
            (out / 'occmesh.osk').write_text('old')
            (out / '.stages' / 'occmesh.done').write_text('2026-12-19 10:00:00\nformat 2\n')
            def run():
                return subprocess.run(cmd, text=True, capture_output=True, check=True).stdout
            self.assertIn('@@ DONE occmesh', run())
            self.assertEqual((out / 'occmesh.osk').read_text(), 'new\n')
            self.assertIn('@@ SKIP occmesh', run())

    def test_unclear_installs_are_refused(self):
        code, out, _ = self.convert(['Skyrim - Voices.bsa'], ['German', 'French'])
        self.assertNotEqual(code, 0)
        self.assertIn('--lang', out)
        code, out, _ = self.convert([], ['German'])
        self.assertNotEqual(code, 0)
        self.assertIn('Skyrim - Voices.bsa', out)

if __name__ == '__main__':
    unittest.main()
