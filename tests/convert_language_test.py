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

if __name__ == '__main__':
    unittest.main()
