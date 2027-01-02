#!/usr/bin/env python3
"""The converter's and the installer's side of Skyrim Special Edition, without game data."""
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import convert_all  # noqa: E402
import opensk_install as inst  # noqa: E402

LANGS = ("chinese", "english", "french", "german", "italian", "japanese", "polish", "russian", "spanish")


def archive(path, files):
    """an archive of version 105 with these names (folder\\name) and nothing in them"""
    folders = {}
    for f in files:
        d, n = f.rsplit("\\", 1)
        folders.setdefault(d, []).append(n)
    names = b"".join(n.encode() + b"\0" for ns in folders.values() for n in ns)
    head = struct.pack("<4s8I", b"BSA\0", 105, 36, 3, len(folders), len(files), sum(len(d) + 1 for d in folders), len(names), 0)
    dirs = b"".join(struct.pack("<QIIQ", 0, len(ns), 0, 0) for ns in folders.values())
    recs = b"".join(bytes([len(d) + 1]) + d.encode() + b"\0" + b"\0" * 16 * len(ns) for d, ns in folders.items())
    path.write_bytes(head + dirs + recs + names)


def special_edition(data, voices="en", without=()):
    data.mkdir(parents=True)
    for n in (["Skyrim.esm", "Update.esm", "Dawnguard.esm", "HearthFires.esm", "Dragonborn.esm", "ccBGSSSE001-Fish.esm", "ccBGSSSE001-Fish.bsa",
               "_ResourcePack.bsa", "_ResourcePack.esl", "Skyrim - Meshes0.bsa", "Skyrim - Meshes1.bsa", f"Skyrim - Voices_{voices}0.bsa"]
              + [f"Skyrim - Textures{i}.bsa" for i in range(9)] + [f"Skyrim - {x}.bsa" for x in ("Animations", "Misc", "Shaders", "Sounds")]):
        if n not in without:
            (data / n).write_bytes(b"x")
    archive(data / "Skyrim - Interface.bsa", ["interface\\translate_english.txt"] + [f"strings\\{e}_{x}.{k}" for e in ("skyrim", "update", "dawnguard")
                                                                                     for x in LANGS for k in ("strings", "dlstrings", "ilstrings")])


class SpecialEditionTest(unittest.TestCase):
    def setUp(self):
        t = tempfile.TemporaryDirectory()
        self.addCleanup(t.cleanup)
        self.root = Path(t.name)
        self.data = self.root / "SE" / "Data"

    def old(self, data):
        (data / "Strings").mkdir(parents=True)
        for n in ("Skyrim.esm", "Skyrim - Voices.bsa"):
            (data / n).write_bytes(b"x")
        for n in convert_all.needed_game_files(str(data)):
            (data / n).write_bytes(b"x")
        (data / "Strings" / "Skyrim_English.STRINGS").write_bytes(b"x")

    def test_what_is_there(self):
        special_edition(self.data)
        d = str(self.data)
        self.assertTrue(convert_all.special_edition(d))
        self.assertEqual(inst.check_skyrim(d), (True, d))
        self.assertIn("(Special Edition)", inst.with_edition(d))
        # the DLCs have no archives of their own, and the creation club's plugins are none of them
        self.assertEqual([n for _, n in convert_all.dlcs_there(d)], ["Dawnguard", "Hearthfire", "Dragonborn"])

    def test_survival_mode(self):
        special_edition(self.data)
        d = str(self.data)
        (self.data / "ccQDRSSE001-SurvivalMode.esl").write_bytes(b"x")
        self.assertEqual(len(convert_all.dlcs_there(d)), 3)  # without its archive
        (self.data / "ccqdrsse001-survivalmode.bsa").write_bytes(b"x")
        self.assertEqual([n for _, n in convert_all.dlcs_there(d)], ["Dawnguard", "Hearthfire", "Dragonborn", "Survival Mode"])
        (self.data / "Dragonborn.esm").unlink()  # it builds on all three
        self.assertEqual(len(convert_all.dlcs_there(d)), 2)

    def test_not_all_there(self):
        special_edition(self.data, without=("Skyrim - Textures3.bsa",))
        self.assertEqual(inst.check_skyrim(str(self.data))[0], False)
        self.assertIn("missing Skyrim - Textures3.bsa (", inst.check_skyrim(str(self.data))[1])
        for i in range(9):
            (self.data / f"Skyrim - Textures{i}.bsa").unlink(missing_ok=True)
        self.assertIn("Textures2.bsa, 6 more (", inst.check_skyrim(str(self.data))[1])

    def test_languages(self):
        """Every copy has all the texts; the voices say which language was installed."""
        special_edition(self.data, voices="de")
        d = str(self.data)
        self.assertEqual(convert_all.voice_language(d), "German")
        self.assertEqual(convert_all.found_languages(d), ["German", "English", "French", "Italian", "Spanish", "Polish", "Russian", "Japanese", "Chinese"])
        self.assertTrue(convert_all.has_strings(d, "Chinese"))
        self.assertFalse(convert_all.has_strings(d, "Czech"))
        self.assertTrue(convert_all.thousands_of_letters(d, "Chinese"))
        self.assertFalse(convert_all.thousands_of_letters(d, "German"))
        self.assertEqual(inst.language({"data": d, "lang": ""})[0], "")  # the menu asks
        (self.data / "Skyrim - Interface.bsa").write_bytes(b"BSA\0")  # cut short
        self.assertEqual(convert_all.found_languages(d), [])

    def test_both_editions(self):
        lib = self.root / "steamapps" / "common"
        special_edition(lib / "Skyrim Special Edition" / "Data")
        with mock.patch.object(convert_all, "steam_libraries", return_value=[str(self.root)]), mock.patch.dict(os.environ):
            os.environ.pop("SKYRIM_DATA", None)
            self.assertEqual(convert_all.default_data(), str(lib / "Skyrim Special Edition" / "Data"))
            self.old(lib / "Skyrim" / "Data")
            self.assertEqual(convert_all.default_data(), str(lib / "Skyrim" / "Data"))
            self.assertEqual(inst.skyrim_candidates(), [str(lib / "Skyrim" / "Data"), str(lib / "Skyrim Special Edition" / "Data")])
        self.assertFalse(convert_all.special_edition(str(lib / "Skyrim" / "Data")))

    @unittest.skipIf(os.name == "nt", "the converter stubs are shell scripts")
    def test_conversion(self):
        """The voices' language, all DLCs, and everything again after going from one edition to the other."""
        special_edition(self.data, voices="de")
        old = self.root / "LE" / "Data"
        self.old(old)
        bins = self.root / "bin"
        bins.mkdir()
        stub = bins / "stub"
        stub.write_text('#!/bin/bash\nwhile [ "$#" -gt 0 ]; do case "$1" in --out) shift; echo x > "$1" ;; esac; shift; done\n')
        stub.chmod(0o755)
        for n in set(convert_all.CONVERTERS) | {"osk-view"}:
            (bins / n).symlink_to(stub)

        def run(data):
            r = subprocess.run([sys.executable, str(ROOT / "scripts" / "convert_all.py"), "--data", str(data), "--out", str(self.root / "out"), "--bin", str(bins),
                                "--only", "occmesh"], text=True, capture_output=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            return r.stdout
        out = run(self.data)
        self.assertIn("(Special Edition)", out)
        self.assertIn("language     German", out)
        self.assertIn("Dawnguard, Hearthfire, Dragonborn", out)
        self.assertIn("@@ SKIP occmesh", run(self.data))
        out = run(old)
        self.assertIn("edition changed from Special Edition to 2011", out)
        self.assertNotIn("@@ SKIP", out)
        self.assertIn("@@ SKIP occmesh", run(old))


if __name__ == "__main__":
    unittest.main()
