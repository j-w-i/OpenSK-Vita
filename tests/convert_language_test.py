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
if [ "$1" = bookpics ]; then echo x > "$3"; fi
while [ "$#" -gt 0 ]; do
  case "$1" in --out) shift; out="$1" ;; --lang) shift; lang="$1" ;; esac
  shift
done
if [ -n "${out:-}" ]; then
  dir=$(dirname "$out")
  printf '%s' "$lang" > "$dir/records.osk"
  for f in actor_records.osk actors_meshes_needed.txt actors_static_needed.txt actors_variants.txt wardrobe_needed.txt; do echo x > "$dir/$f"; done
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

    def test_a_converter_that_vanished(self):
        """Issue #163: a virus scanner took osk-tex.exe away while the conversion ran."""
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            cmd = self.make(root, ['Skyrim - Voices.bsa'], ['German'])
            env = dict(os.environ, PATH=f"{root / 'bin'}{os.pathsep}{os.environ.get('PATH', '')}")
            (root / 'bin' / 'osk-audio').unlink()  # before it starts
            r = subprocess.run(cmd, text=True, capture_output=True, env=env)
            self.assertEqual(r.returncode, 1)
            self.assertIn('osk-audio is missing from the bin folder or blocked', r.stderr)
            taker = root / 'bin' / 'taker'  # ... and while its stage runs
            taker.write_text(f'#!/bin/bash\nrm -f "{root}/bin/osk-soundscape"\nexit 0\n')
            taker.chmod(0o755)
            (root / 'bin' / 'osk-audio').symlink_to(taker)
            r = subprocess.run(cmd, text=True, capture_output=True, env=env)
            self.assertEqual(r.returncode, 1)
            self.assertIn('osk-soundscape is missing from the bin folder or blocked', r.stderr)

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

    def test_chinese(self):
        """Issue #162: Chinese strings, and a translation in the English files, are told apart from what was made before."""
        text = 8 * b'\0' + '\u5929\u9645\u7701'.encode() * 500
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            cmd = self.make(root, ['Skyrim - Voices.bsa'], ['Chinese'])
            cmd[-1] = 'occmesh'
            strings = root / 'Data' / 'Strings'
            (strings / 'Skyrim_Chinese.STRINGS').write_bytes(text)
            def run():
                return subprocess.run(cmd, text=True, capture_output=True, check=True).stdout
            self.assertIn('language     Chinese', run())
            self.assertEqual((root / 'out/.stages/language').read_text(), 'Chinese 3\n')
            self.assertIn('@@ SKIP occmesh', run())
            (strings / 'Skyrim_Chinese.STRINGS').unlink()
            (strings / 'Skyrim_English.STRINGS').write_bytes(b'x')
            run()
            self.assertEqual((root / 'out/.stages/language').read_text(), 'English\n')
            (strings / 'Skyrim_English.STRINGS').write_bytes(text)
            self.assertIn('completed stages will be rebuilt', run())
            self.assertEqual((root / 'out/.stages/language').read_text(), 'English 3\n')

    def test_translated_signs(self):
        """A translation's own signs arrive, change or go: what shows them is made again, the rest is kept."""
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            cmd = self.make(root, ['Skyrim - Voices.bsa'], ['Chinese'])
            signs, bsa = root / 'signs', root / 'bin' / 'osk-bsa'
            signs.write_text('')
            bsa.unlink()
            bsa.write_text(f'#!/bin/bash\necho "$*" > "{root}/asked"\n[ "$1" = writing ] && cat "{signs}"\nexit 0\n')
            bsa.chmod(0o755)
            tell = root / 'bin' / 'osk-occmesh'
            tell.unlink()
            tell.write_text(f'#!/bin/bash\necho "$OSK_LANG" > "{root}/lang"\nwhile [ "$#" -gt 0 ]; do case "$1" in --out) shift; echo new > "$1" ;; esac; shift; done\n')
            tell.chmod(0o755)
            env = dict(os.environ, PATH=f"{root / 'bin'}{os.pathsep}{os.environ.get('PATH', '')}")
            def run(only):
                return subprocess.run(cmd[:-1] + [only], text=True, capture_output=True, check=True, env=env).stdout
            self.assertIn('@@ DONE occmesh', run('occmesh'))
            self.assertEqual((root / 'lang').read_text(), 'Chinese\n')
            self.assertEqual((root / 'asked').read_text(), f"writing {root / 'Data'} Chinese\n")
            run('audio')
            self.assertIn('@@ SKIP occmesh', run('occmesh'))
            signs.write_text('0123456789abcdef textures/clutter/signage/a.dds /x/Data (loose files)\n')
            text = run('occmesh')
            self.assertIn('@@ DONE occmesh', text)
            self.assertIn('1 signs, books and maps', text)
            self.assertIn('@@ SKIP occmesh', run('occmesh'))
            self.assertIn('@@ SKIP audio', run('audio'))
            signs.write_text('')
            self.assertIn('@@ DONE occmesh', run('occmesh'))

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

    def test_the_logo_film(self):
        """Made when the game has one; without it, or with an ffmpeg that cannot, the conversion goes on."""
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            cmd = self.make(root, ['Skyrim - Voices.bsa'], ['English'])
            cmd[-1] = 'film'
            out, ffmpeg = root / 'out', root / 'ffmpeg'
            def run(does, *extra):
                ffmpeg.write_text(f'#!/bin/bash\n{does}\n')
                ffmpeg.chmod(0o755)
                r = subprocess.run(cmd + list(extra), text=True, capture_output=True, check=True, env=dict(os.environ, FFMPEG=str(ffmpeg)))
                self.assertFalse((out / 'intro.mp4.tmp').exists())
                return r.stdout, (out / 'opensk_manifest.txt').read_text()
            makes = 'echo "$*" > "$(dirname "$0")/told"; echo film > "${@: -1}"'
            text, listed = run(makes)
            self.assertIn('@@ DONE film', text)
            self.assertFalse((out / 'intro.mp4').exists() or 'intro.mp4' in listed or (root / 'told').exists())
            (root / 'Data' / 'Video').mkdir()
            (root / 'Data' / 'Video' / 'BGS_LOGO.BIK').write_bytes(b'x')
            text, listed = run('echo half > "${@: -1}"; exit 1', '--redo', 'film')
            self.assertIn('could not make the logo film', text)
            self.assertFalse((out / 'intro.mp4').exists() or 'intro.mp4' in listed)
            text, listed = run(makes, '--redo', 'film')
            self.assertEqual((out / 'intro.mp4').read_text(), 'film\n')
            self.assertIn('Data/Video/BGS_LOGO.BIK', (root / 'told').read_text())
            self.assertIn('extra intro.mp4 5\n', listed)
            self.assertIn('@@ SKIP film', run('exit 1')[0])

    def test_unclear_installs_are_refused(self):
        code, out, _ = self.convert(['Skyrim - Voices.bsa'], ['German', 'French'])
        self.assertNotEqual(code, 0)
        self.assertIn('--lang', out)
        code, out, _ = self.convert([], ['German'])
        self.assertNotEqual(code, 0)
        self.assertIn('Skyrim - Voices.bsa', out)

if __name__ == '__main__':
    unittest.main()
