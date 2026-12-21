#!/usr/bin/env python3
"""The conversion script without game data: every language's files are found, a run that was cut off goes on, an update or
another language remakes what it has to and nothing else, and what is wrong is said in words. The converters are a stub
that writes the files each stage has to leave; the folders have spaces and letters of other languages in their names."""
import contextlib
import io
import os
from pathlib import Path
import shutil
import signal
import struct
import subprocess
import sys
import tempfile
import time
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import convert_all as ca  # noqa: E402

LANGS = ca.LANGUAGES


def bsa(names=()):
    """an archive that only has names"""
    folder, blob = b"strings\0", b"".join(n.encode("cp1252") + b"\0" for n in names)
    head = struct.pack("<4s8I", b"BSA\0", 104, 36, 3, 1, len(names), len(folder), len(blob), 0)
    return head + b"\0" * 16 + bytes([len(folder)]) + folder + b"\0" * (16 * len(names)) + blob


def pak(entries, order=None):
    """an OSKP pak of {key: bytes}, its contents in the given order"""
    body, at = b"", {}
    for k in order or sorted(entries):
        body += b"\0" * (-(64 + len(body)) % 64)
        at[k] = 64 + len(body)
        body += entries[k]
    toc = b"".join(struct.pack("<QQIIHHI", k, at[k], len(entries[k]), len(entries[k]), 1, 0, 0xFFFFFFFF) for k in sorted(entries))
    head = struct.pack("<IHHIIQQQI", 0x504B534F, 1, 64, len(entries), 0, 64 + len(body), 0, 0, 0)
    return head + b"\0" * (64 - len(head)) + body + toc


class Base(unittest.TestCase):
    def setUp(self):
        self.root = Path(tempfile.mkdtemp(prefix="osk Zo\u00eb \u0418\u0433\u0440\u044b \u904a\u3073 "))
        self.addCleanup(shutil.rmtree, self.root, ignore_errors=True)
        self.data = self.root / "Skyrim" / "Data"

    def game(self, langs=("English",), voices=("Skyrim - Voices.bsa",), spell=str, packed=(), ini=""):
        shutil.rmtree(self.root / "Skyrim", ignore_errors=True)
        (self.data / spell("Strings")).mkdir(parents=True)
        for n in ("Skyrim.esm", "Update.esm"):
            (self.data / spell(n)).write_bytes(b"TES4" + b"\0" * 20)
        for n in ca.GAME_ARCHIVES + tuple(voices):
            names = [f"skyrim_{x.lower()}.strings" for x in packed] if n == "Skyrim - Interface.bsa" else []
            (self.data / spell(n)).write_bytes(bsa(names))
        for x in langs:
            (self.data / spell("Strings") / spell(f"Skyrim_{x}.STRINGS")).write_bytes(b"x")
        if ini:
            (self.data.parent / "Skyrim_default.ini").write_text(f"[General]\nsLanguage={ini}\n")
        return str(self.data)


class GameFiles(Base):
    def test_every_language_in_any_spelling(self):
        for lang in LANGS:
            for spell in (str, str.lower, str.upper):
                with self.subTest(lang=lang, spell=spell.__name__):
                    data = self.game([lang], spell=spell)
                    self.assertEqual(ca.check_game(data), "")
                    self.assertEqual(ca.choose_language(data), (lang, "", ""))
                    self.assertTrue(ca.game_file(data, "Skyrim - Meshes.bsa"))

    def test_voice_archive_names(self):
        for name in ("Skyrim - Voices.bsa", "Skyrim - Voices_de0.bsa", "Skyrim - Voices_Spanish.bsa", "SKYRIM - VOICES_ES.BSA"):
            self.assertEqual(ca.check_game(self.game(["German"], [name])), "")
        why = ca.check_game(self.game(["German"], ["Skyrim - VoicesExtra.bsa"]))
        self.assertIn('"Skyrim - Voices.bsa"', why)
        self.assertIn("Verify integrity", why)

    def test_extra_files_do_not_disturb(self):
        data = self.game(["French"])
        for n in ("HighResTexturePack01.bsa", "HighResTexturePack01.esp", "Dawnguard.esm", "Skyrim - Shaders.bsa", "mod.esp"):
            (self.data / n).write_bytes(b"not read")
        self.assertEqual((ca.check_game(data), ca.choose_language(data)[0]), ("", "French"))

    def test_what_is_wrong_is_said(self):
        data = self.game()
        self.assertIn("does not exist", ca.check_game(data + "2"))
        self.assertIn("choose the Data folder inside it", ca.check_game(str(self.data.parent)))
        (self.data / "Skyrim - Sounds.bsa").unlink()
        self.assertIn('has no "Skyrim - Sounds.bsa"', ca.check_game(data))
        (self.data / "Skyrim - Sounds.bsa").write_bytes(b"\0" * 100)  # a download that was cut off
        self.assertIn("damaged or not finished downloading", ca.check_game(data))
        (self.data / "Skyrim - Sounds.bsa").write_bytes(struct.pack("<4sI", b"BSA\0", 105))
        self.assertIn("not from Skyrim (2011)", ca.check_game(data))
        self.game()
        (self.data.parent / "SkyrimSE.exe").write_bytes(b"x")
        self.assertIn("Special Edition", ca.check_game(data))

    def test_which_language(self):
        pick = ca.choose_language
        self.assertEqual(pick(self.game(["English", "French"]))[0], "English")
        self.assertEqual(pick(self.game(["English", "French"], ini="FRENCH"))[0], "French")
        self.assertEqual(pick(self.game(["English", "French"]), "french")[0], "French")
        self.assertIn("--lang", pick(self.game(["German", "French"]))[2])
        # the interface archive carries several languages whichever was bought
        five = LANGS[:5]
        self.assertEqual(pick(self.game([], packed=five, ini="SPANISH"))[0], "Spanish")
        self.assertEqual(pick(self.game(["Italian"], packed=five))[0], "Italian")
        self.assertEqual(pick(self.game(["Italian"], packed=five), "German")[0], "German")
        why = pick(self.game(["Polish"]), "Czech")[2]
        self.assertIn("It has: Polish", why)
        self.assertIn("Language", why)
        self.assertIn("no Skyrim text", pick(self.game([]))[2])


class Run(Base):
    """whole runs, the converters replaced"""

    def setUp(self):
        super().setUp()
        self.game(["English", "German"])
        self.out = self.root / "Ausgabe \u00fc \u51fa\u529b"
        self.bins = self.root / "bin"
        self.bins.mkdir()
        for n in ca.CONVERTERS + ["osk-view", "ffmpeg"]:
            p = self.bins / (n + ca.EXE)
            p.write_bytes(b"")
            p.chmod(0o755)
        self.text = {}      # file name -> its contents, by default its name
        self.stop_in = ""   # stage that is cut off half-way
        self.ran = []

    def make(self, conv, stage):
        self.ran.append(stage)
        outs = ca.stage_outs(stage, conv.extra_voices) + ca.SIDE_OUTS.get(stage, [])
        for i, f in enumerate(outs):
            if stage == self.stop_in and i == len(outs) // 2:
                raise KeyboardInterrupt
            text = self.text.get(f, f + (conv.lang if stage in ("records", "ui") and f.endswith(".osk") else ""))
            keys = {1: text.encode(), 2: b"same"}
            # the layout stage turns the big files round
            blob = pak(keys) if f.endswith(".osk") else text.encode()
            Path(conv.o(f)).write_bytes(blob)
        if stage == "relayout":
            Path(conv.o("meshes.osk")).write_bytes(pak({1: self.text.get("meshes.osk", "meshes.osk").encode(), 2: b"same"}, [2, 1]))

    def convert(self, *args):
        """(exit code, stages that ran, output)"""
        self.ran, stages = [], {f"stage_{s}": (lambda conv, s=s: self.make(conv, s)) for s in ca.STAGES}
        text = io.StringIO()
        with mock.patch.multiple(ca.Converter, **stages), mock.patch.dict(os.environ, FFMPEG=str(self.bins / "ffmpeg")), \
                contextlib.redirect_stdout(text), contextlib.redirect_stderr(text):
            try:
                code = ca.main(["--data", str(self.data), "--out", str(self.out), "--bin", str(self.bins), *args])
            except SystemExit as e:
                code = e.code
            except KeyboardInterrupt:
                code = 130
        while ca.LOCKS:  # as when the process ends
            ca.LOCKS.pop().close()
        return code, self.ran, text.getvalue()

    def mark(self, stage, fmt=None):
        """the mark an older version left"""
        lines = "2026-12-19 10:00:00\n" + (f"format {fmt}\n" if fmt else "")
        (self.out / ".stages" / (stage + ".done")).write_text(lines)

    def manifest(self):
        return (self.out / "opensk_manifest.txt").read_text()

    def test_whole_run_then_nothing(self):
        code, ran, out = self.convert()
        self.assertEqual((code, ran), (0, ca.STAGES), out)
        self.assertIn("complete yes", self.manifest())
        code, ran, out = self.convert()
        self.assertEqual((code, ran), (0, []), out)

    def test_goes_on_after_a_stop(self):
        self.stop_in = "meshes"
        code, ran, _ = self.convert()
        self.assertEqual((code, ran[-1]), (130, "meshes"))
        self.assertIn("complete no", self.manifest())
        (self.out / "meshes.osk.tmp").write_bytes(b"half")
        self.stop_in = ""
        code, ran, out = self.convert()
        self.assertEqual((code, ran), (0, ca.STAGES[ca.STAGES.index("meshes"):]), out)
        self.assertFalse((self.out / "meshes.osk.tmp").exists())

    def test_update_from_the_last_release(self):
        """v0.6.0's marks, made for one language, with nothing but what changed remade"""
        old = {"env": 0, "records": 5, "scripts": 2, "questai": 2, "actors": 3, "player": 4, "meshes": 2, "world": 2, "world2": 2,
               "lodblk": 2, "anims": 2, "collision": 2, "effects": 4, "ui": 2, "audio": 3, "voices": 2, "occmesh": 2, "physics": 4}
        self.convert("--skip", "pvs")
        for s in ca.STAGES:
            if s != "pvs":
                self.mark(s, old.get(s))
        same = {s for s in ca.STAGES if ca.STAGE_FORMAT.get(s, 1) == (old.get(s) or 1)}
        self.assertTrue({"lodblk", "navmesh", "player"} <= same)
        self.assertNotIn("records", same)
        code, ran, out = self.convert("--skip", "pvs")
        self.assertEqual(code, 0, out)
        # the files came out the same, so only the older formats and what records positions in the big files
        layout = {"textail", "relayout", "atsolid"}
        self.assertEqual(set(ran), (set(ca.STAGES) - same - {"pvs"}) | layout, out)
        self.assertIn("made by an older version", out)
        self.assertIn("complete yes", self.manifest())

    def test_what_follows_from_a_changed_file(self):
        self.convert()
        self.mark("doors", 1)
        self.assertEqual(self.convert()[1], ["doors"])  # nobody reads its file
        self.text["navmesh.osk"] = "other"
        self.mark("anims", 1)
        self.assertEqual(self.convert("--redo", "navmesh")[1], ["anims", "navmesh", "pvs"])
        self.text["anims.osk"] = "other"  # people and faces are fitted to the skeletons in it; their files stay the same
        self.assertEqual(self.convert("--redo", "anims")[1], ["anims", "actors", "chargen", "textail", "relayout", "atsolid"])
        # the big files' new order alone is no change
        self.assertEqual(self.convert("--redo", "relayout")[1], ["relayout", "atsolid"])

    def test_a_stop_does_not_lose_what_follows(self):
        self.convert()
        self.text["meshes.osk"] = "other"
        self.stop_in = "meshes"
        self.assertEqual(self.convert("--redo", "meshes")[0], 130)
        self.stop_in = "lodblk"
        self.assertEqual(self.convert("--redo", "lodblk")[0], 130)
        self.stop_in = ""
        ran = self.convert()[1]
        for s in ("lodblk", "ui", "worldmap", "lodsnow", "occmesh", "pvs", "relayout", "atsolid"):
            self.assertIn(s, ran)
        for s in ("records", "scripts", "anims", "actors", "audio", "collision"):
            self.assertNotIn(s, ran)
        self.assertEqual(self.convert()[1], [])

    def test_another_language(self):
        self.convert()
        code, ran, out = self.convert("--lang", "german")
        self.assertIn("language     German", out)
        self.assertIn("language changed from English to German", out)
        self.assertTrue(set(ca.TEXT_STAGES) <= set(ran))
        for s in ("scripts", "env", "anims", "actors", "player", "meshes", "collision", "effects"):
            self.assertNotIn(s, ran)
        self.assertEqual(self.convert("--lang", "German")[1], [])
        # cut off in the middle of a change of language: the rest follows, whatever was chosen before
        self.stop_in = "audio"
        self.convert("--lang", "English")
        self.stop_in = ""
        ran = self.convert("--lang", "English")[1]
        self.assertIn("audio", ran)
        self.assertIn("ui", ran)
        self.assertNotIn("records", ran)

    def test_older_marks_carry_their_folder_language(self):
        self.convert("--lang", "German")
        for s in ca.TEXT_STAGES:
            self.mark(s, ca.STAGE_FORMAT.get(s, 1))  # as before a mark had a language
        self.assertEqual(self.convert("--lang", "German")[1], [])

    def test_failures_say_what_to_do(self):
        def fail(text, rc):
            def stage(conv):
                conv.echo(text)
                raise ca.StageFail(rc)
            return stage
        for text, rc, words in (("No space left on device", 1, "disk is full"), ("", -9, "out of memory"),
                                ("convert_all: cannot run osk-script: x", 127, "virus scanner"), ("bad", 1, "Verify integrity")):
            with mock.patch.object(self, "make", side_effect=lambda conv, s: s == "scripts" and fail(text, rc)(conv) or
                                   Run.make(self, conv, s)):
                code, _, out = self.convert()
            self.assertEqual(code, 1)
            self.assertIn("@@ FAIL scripts", out)
            self.assertIn(words, out)

    def test_too_little_space(self):
        small = shutil._ntuple_diskusage(10 << 30, 9 << 30, 1 << 30)
        with mock.patch.object(ca.shutil, "disk_usage", return_value=small):
            code, ran, out = self.convert()
        self.assertEqual((code, ran), (1, []))
        self.assertIn("1.0 GB free; this needs", out)

    def test_folders_that_cannot_be_used(self):
        for out in (self.data, self.data / "x"):
            self.out = out
            self.assertEqual(self.convert()[0], 1)
        self.out = self.root / "bin" / "ffmpeg" / "x"  # below a file
        code, _, text = self.convert()
        self.assertEqual(code, 1)
        self.assertIn("cannot write to the output folder", text)

    def test_content_not_order(self):
        a, b = self.root / "a.osk", self.root / "b.osk"
        keys = {5: b"five" * 40, 9: b"nine", 7: b""}
        a.write_bytes(pak(keys))
        b.write_bytes(pak(keys, [9, 7, 5]))
        self.assertNotEqual(a.read_bytes(), b.read_bytes())
        self.assertEqual(ca.content_id(a), ca.content_id(b))
        b.write_bytes(pak({**keys, 9: b"Nine"}))
        self.assertNotEqual(ca.content_id(a), ca.content_id(b))
        self.assertEqual(ca.content_id(self.root / "none"), "")


@unittest.skipIf(os.name == "nt", "the converter stub is a shell script")
class Processes(Base):
    def test_two_at_once_and_a_stop(self):
        """the script itself: a second run in the same folder is refused; stopping it stops the converter it runs"""
        self.game(["Russian"])
        bins, out = self.root / "bin", self.root / "out"
        bins.mkdir()
        stub = bins / "stub"
        stub.write_text('#!/bin/sh\necho $$ > "$(dirname "$0")/pid"\necho "$@" > "$(dirname "$0")/args"\nexec sleep 60\n')
        stub.chmod(0o755)
        for n in ca.CONVERTERS + ["osk-view", "ffmpeg"]:
            (bins / n).symlink_to(stub)
        cmd = [sys.executable, str(ROOT / "scripts/convert_all.py"), "--data", str(self.data), "--out", str(out), "--bin", str(bins),
               "--only", "records"]
        first = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        try:
            for _ in range(600):
                if (bins / "pid").exists() and (bins / "pid").read_text().strip() and (bins / "args").exists():
                    break
                time.sleep(0.1)
            pid = int((bins / "pid").read_text())
            second = subprocess.run(cmd, capture_output=True, text=True)
            self.assertEqual(second.returncode, 1)
            self.assertIn("another conversion is running", second.stderr)
            self.assertIn("--lang Russian", (bins / "args").read_text())
            first.send_signal(signal.SIGTERM)
            text = first.communicate(timeout=60)[0]
            self.assertEqual(first.returncode, 130, text)
            with self.assertRaises(ProcessLookupError):
                os.kill(pid, 0)
        finally:
            first.kill()
            first.wait()


if __name__ == "__main__":
    unittest.main()
