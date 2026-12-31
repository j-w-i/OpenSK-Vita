#!/usr/bin/env python3
"""The installer's copy to a Vita and its read-back check, on a folder that stands in for the Vita's ux0 (no game
data, no Vita). On Windows the folder is also mounted as a drive letter (subst) so the Vita search sees it, and the
read-back goes through FILE_FLAG_NO_BUFFERING."""
import os
import shutil
import string
import subprocess
import sys
import tempfile
import time
import unittest
from unittest import mock

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "scripts"))
import opensk_install as inst  # noqa: E402


def wait(job, timeout=120):
    t = time.time()
    while job.result is None and time.time() - t < timeout:
        time.sleep(0.05)
    return job.result


class InstallerCopyTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="osk_install_test_")
        self.out = os.path.join(self.tmp, "converted")
        self.card = os.path.join(self.tmp, "card")
        os.makedirs(self.out)
        for d in ("data", "app", "license"):
            os.makedirs(os.path.join(self.card, d))
        # sizes around the 4 MiB copy chunk and the 512-byte sectors, and one past the "big file" compare (16 MiB)
        self.files = {"a.osk": 0x1234, "b.osk": (4 << 20) + 513, "c.oswz": 1, "d.osk": (17 << 20) + 4095}
        for i, (name, size) in enumerate(self.files.items()):
            with open(os.path.join(self.out, name), "wb") as f:
                f.write(bytes((j * 7 + i) & 0xFF for j in range(min(size, 4096))) * (size // 4096) +
                        bytes((j * 7 + i) & 0xFF for j in range(size % 4096)))
        with open(os.path.join(self.out, "opensk_manifest.txt"), "w") as f:
            f.write("# test\ncomplete yes\n")
            for name, size in self.files.items():
                f.write(f"file {name} {size}\n")
        self.marks(inst.convert_all.STAGE_FORMAT)
        self.drive = None
        self.vpk = inst.find_vpk
        inst.find_vpk = lambda: ""  # no VPK in this test

    def marks(self, formats, stages=None):
        """the marks convert_all leaves, at these formats (a stage not in them: 1)"""
        d = os.path.join(self.out, ".stages")
        shutil.rmtree(d, ignore_errors=True)
        os.makedirs(d)
        for s in stages or [s for s in inst.convert_all.STAGES if s != "pvs"]:
            with open(os.path.join(d, s + ".done"), "w") as f:
                f.write(f"2026-12-19 10:00:00\nformat {formats.get(s, 1)}\n")

    def tearDown(self):
        inst.find_vpk = self.vpk
        if self.drive:
            subprocess.run(["subst", self.drive, "/d"], capture_output=True)
        shutil.rmtree(self.tmp, ignore_errors=True)

    def vita(self):
        """the card as the installer would see it: a drive letter on Windows (subst), else the folder"""
        if not inst.WINDOWS:
            return self.card
        used = set(inst.windows_drives()) | {f"{c}:\\" for c in "ABC"}
        for c in reversed(string.ascii_uppercase):
            if f"{c}:\\" not in used and not os.path.exists(f"{c}:\\"):
                if subprocess.run(["subst", f"{c}:", self.card], capture_output=True).returncode == 0:
                    self.drive = f"{c}:"
                    break
        self.assertIsNotNone(self.drive, "no free drive letter for subst")
        v = self.drive + "\\"
        import ctypes
        if ctypes.windll.kernel32.GetDriveTypeW(ctypes.c_wchar_p(v)) not in (2, 3):  # Wine: subst drives do not work
            return self.card
        self.assertIn(v, inst.find_vitas(), "the Vita search does not see the subst drive")
        return v

    def test_copy_verify_and_damage(self):
        files, problem = inst.manifest_state(self.out)
        self.assertEqual(problem, "")
        self.assertEqual(files, self.files)
        conf = {"out": self.out}
        vol = self.vita()
        job = inst.CopyJob(conf, vol, files)
        self.assertEqual(wait(job), "ok", "\n".join(job.log))
        dest = inst.vita_target(vol)[0]
        for name in self.files:
            self.assertEqual(inst.compare_uncached(os.path.join(dest, name), os.path.join(self.out, name)), "", name)
        # a second copy finds everything up to date
        job = inst.CopyJob(conf, vol, files)
        self.assertEqual(wait(job), "ok")
        self.assertTrue(any("0 files to copy" in line for line in job.log), "\n".join(job.log))
        # one changed byte near the end of a big file is found by the uncached read-back
        p = os.path.join(dest, "d.osk")
        with open(p, "r+b") as f:
            f.seek(self.files["d.osk"] - 3)
            b = f.read(1)
            f.seek(-1, 1)
            f.write(bytes([b[0] ^ 0xFF]))
        job = inst.VerifyJob(conf, vol, files)
        self.assertEqual(wait(job), "fail")
        self.assertEqual(job.bad, ["d.osk"])
        self.assertIn("differs near byte", inst.compare_uncached(p, os.path.join(self.out, "d.osk")))
        # a short file on the card
        with open(os.path.join(dest, "c.oswz"), "wb"):
            pass
        self.assertIn("size 0", inst.compare_uncached(os.path.join(dest, "c.oswz"), os.path.join(self.out, "c.oswz")))

    def test_a_reconverted_pak_is_not_kept(self):
        # A pak converted again can keep its size and both ends while its middle differs. The cheap test must not call it
        # up to date: on 2026-12-25 two stale paks stayed on a card, and only a full read found them.
        conf = {"out": self.out}
        vol = self.vita()
        job = inst.CopyJob(conf, vol, self.files)
        self.assertEqual(wait(job), "ok", "\n".join(job.log))
        dest = inst.vita_target(vol)[0]
        name = "d.osk"  # past the 16 MiB "big file" compare, so only its ends are read
        src = os.path.join(self.out, name)
        with open(src, "r+b") as f:
            f.seek(self.files[name] // 2)
            b = f.read(1)
            f.seek(-1, 1)
            f.write(bytes([b[0] ^ 0xFF]))
        later = time.time() + 60  # convert_all wrote it after the copy on the card was made
        os.utime(src, (later, later))
        self.assertFalse(inst.same_file(src, os.path.join(dest, name), self.files[name]))
        job = inst.CopyJob(conf, vol, self.files)
        self.assertEqual(wait(job), "ok", "\n".join(job.log))
        self.assertEqual(inst.compare_uncached(os.path.join(dest, name), src), "", "the stale pak was kept")

    @unittest.skipIf(inst.WINDOWS, "the Windows read-back does not go through os.pread")
    def test_a_short_read_is_not_a_difference(self):
        # A read of a card can come back short without the file ending; comparing it with a full read reported a
        # difference that was not there (2026-12-25: two good paks called bad, each at a chunk boundary).
        conf = {"out": self.out}
        vol = self.vita()
        job = inst.CopyJob(conf, vol, self.files)
        self.assertEqual(wait(job), "ok", "\n".join(job.log))
        dest = inst.vita_target(vol)[0]
        name = "d.osk"
        card = os.path.join(dest, name)
        full, ino = os.pread, os.stat(card).st_ino

        def short(fd, n, off):  # only the card hands back less than was asked for, as a slow device may
            if os.fstat(fd).st_ino == ino:
                return full(fd, min(n, 512), off)
            return full(fd, n, off)

        with mock.patch.object(os, "pread", short):
            why = inst.compare_uncached(card, os.path.join(self.out, name))
        self.assertEqual(why, "", "a short read was taken for a difference")

    def test_room_for_the_copy(self):
        """a file that replaces an older one needs its whole size: the old one goes only once the new one is complete"""
        conf, vol, files = {"out": self.out}, self.vita(), dict(self.files)
        dest = inst.vita_target(vol)[0]
        os.makedirs(dest, exist_ok=True)
        with open(os.path.join(dest, "d.osk"), "wb") as f:
            f.truncate(self.files["d.osk"] - 1000)
        rest = sum(s for n, s in self.files.items() if n != "d.osk")
        usage = shutil.disk_usage(vol)
        real = inst.shutil.disk_usage
        try:
            for free, want in ((rest + self.files["d.osk"] - 1, "fail"), (rest + self.files["d.osk"] + 1, "ok")):
                inst.shutil.disk_usage = lambda _: usage._replace(free=free + (64 << 20))
                job = inst.CopyJob(conf, vol, files)
                self.assertEqual(wait(job), want, "\n".join(job.log))
                if want == "fail":
                    self.assertIn("not enough space", job.error)
        finally:
            inst.shutil.disk_usage = real

    def test_the_game_knows_the_formats(self):
        """engine/app/data_check.c asks for what this converter writes, part by part"""
        import re
        with open(os.path.join(ROOT, "engine", "app", "data_check.c"), encoding="utf-8") as f:
            table = f.read().split("osk_data_formats[] = {")[1].split("{NULL, 0}")[0]
        c = inst.convert_all
        self.assertEqual({n: int(v) for n, v in re.findall(r'\{"(\w+)", (\d+)(?:, \d+)?\}', table)},
                         {s: c.STAGE_FORMAT.get(s, 1) for s in c.STAGES if s not in c.OPTIONAL_STAGES})
        # the installer brings the list of files to the card, and leaves it there when it tidies up
        files, _ = inst.manifest_state(self.out)
        vol = self.vita()
        self.assertEqual(wait(inst.CopyJob({"out": self.out}, vol, files)), "ok")
        dest = inst.vita_target(vol)[0]
        self.assertEqual(inst.compare_uncached(os.path.join(dest, inst.MANIFEST), os.path.join(self.out, inst.MANIFEST)), "")
        self.assertFalse([n for _, n in inst.vita_leftovers(vol, files) if "manifest" in n])

    def test_the_logo_film(self):
        """copied like the rest, and nobody's leftover: also one of the player's own stays"""
        vol = self.vita()
        dest = inst.vita_target(vol)[0]
        os.makedirs(dest, exist_ok=True)
        film = os.path.join(dest, "intro.mp4")
        with open(film, "wb") as f:
            f.write(b"my own")
        files, _ = inst.manifest_state(self.out)
        self.assertEqual(inst.vita_leftovers(vol, files), [])
        with open(os.path.join(self.out, "intro.mp4"), "wb") as f:
            f.write(b"the converter's")
        with open(os.path.join(self.out, inst.MANIFEST), "a") as f:
            f.write("extra intro.mp4 15\n")
        files, problem = inst.manifest_state(self.out)
        self.assertEqual((files, problem), (dict(self.files, **{"intro.mp4": 15}), ""))
        self.assertEqual(wait(inst.CopyJob({"out": self.out}, vol, files)), "ok")
        with open(film, "rb") as f:
            self.assertEqual(f.read(), b"the converter's")
        self.assertEqual(inst.vita_leftovers(vol, files), [])

    def test_files_of_an_older_version(self):
        """An unchanged v0.6.0 conversion is not ready to copy: the game reads newer formats."""
        v060 = {"records": 5, "scripts": 2, "questai": 2, "actors": 3, "player": 4, "meshes": 2, "world": 2, "world2": 2,
                "lodblk": 2, "anims": 2, "collision": 2, "effects": 4, "ui": 2, "audio": 3, "voices": 2, "occmesh": 2,
                "physics": 4}
        self.marks(v060)
        files, problem = inst.manifest_state(self.out)
        self.assertIsNone(files)
        self.assertIn("outdated", problem)
        rows = inst.status({"data": "", "out": self.out})
        self.assertIn(("Converted", False), [r[:2] for r in rows])
        old = inst.convert_all.outdated_stages(self.out)
        self.assertIn("occmesh", old)  # its converter did not change, what it is made from did
        self.assertNotIn("textail", old)
        self.assertNotIn("pvs", old)  # optional
        # whichever number is raised next counts too
        now = inst.convert_all.STAGE_FORMAT
        self.marks(now)
        self.assertEqual(inst.manifest_state(self.out), (self.files, ""))
        with mock.patch.dict(now, navmesh=now.get("navmesh", 1) + 1):
            self.assertEqual(inst.convert_all.outdated_stages(self.out), ["navmesh"])
            self.assertIn("outdated", inst.manifest_state(self.out)[1])
        # a stage without a mark, a mark without a number
        os.remove(os.path.join(self.out, ".stages", "doors.done"))
        with open(os.path.join(self.out, ".stages", "ui.done"), "w") as f:
            f.write("2026-12-01 10:00:00\n")
        self.assertEqual(sorted(inst.convert_all.outdated_stages(self.out)), ["doors", "ui"])
        shutil.rmtree(os.path.join(self.out, ".stages"))
        self.assertIn("outdated", inst.manifest_state(self.out)[1])

    def test_the_installed_program(self):
        """Issue #231: what the VPK holds replaces what is installed, not only eboot.bin; the program itself comes last."""
        import zipfile
        vpk, app = os.path.join(self.tmp, "OpenSKVita.vpk"), os.path.join(self.card, "app", inst.TITLE_ID)
        parts = {"eboot.bin": b"new program", "sce_sys/param.sfo": b"new version", "sce_sys/livearea/contents/bg0.png": b"new picture"}
        with zipfile.ZipFile(vpk, "w") as z:
            for n, d in parts.items():
                z.writestr(n, d)
        os.makedirs(os.path.join(app, "sce_sys", "package"))
        for n in ("eboot.bin", "sce_sys/param.sfo", "sce_sys/package/head.bin"):
            with open(os.path.join(app, *n.split("/")), "wb") as f:
                f.write(b"old")
        def read(n):
            with open(os.path.join(app, *n.split("/")), "rb") as f:
                return f.read()
        inst.find_vpk = lambda: vpk
        files, _ = inst.manifest_state(self.out)
        job = inst.CopyJob({"out": self.out}, self.card, files)  # not asked for: left alone
        self.assertEqual(wait(job), "ok", job.error)
        self.assertEqual(read("eboot.bin"), b"old")
        job = inst.CopyJob({"out": self.out}, self.card, files, update_eboot=True)
        self.assertEqual(wait(job), "ok", job.error)
        self.assertEqual({n: read(n) for n in parts}, parts)
        self.assertEqual(read("sce_sys/package/head.bin"), b"old")  # the Vita's own
        self.assertEqual(job.copied[-1][2], "eboot.bin (installed game)")

    def test_the_language(self):
        """Issues #193, #238: the languages of the player's copy are shown, one is chosen before converting and kept."""
        data = os.path.join(self.tmp, "Data")
        os.makedirs(os.path.join(data, "strings"))
        conf = {"data": data, "out": self.out}
        def add(*names):
            for n in names:
                open(os.path.join(data, "strings", n), "wb").close()
        self.assertEqual(inst.language(conf), ("", []))
        add("Skyrim_German.STRINGS", "Skyrim_German.DLSTRINGS", "Update_French.STRINGS")
        self.assertEqual(inst.language(conf), ("German", ["German"]))
        self.assertEqual(inst.convert_options(conf), ["--lang", "German"])  # the only one: nothing to ask
        add("skyrim_english.strings", "Skyrim_turkish.STRINGS")
        self.assertEqual(inst.language(conf), ("", ["English", "German", "Turkish"]))
        self.assertEqual(inst.convert_options(conf), [])
        conf["lang"] = "german"
        self.assertEqual(inst.convert_options(conf), ["--lang", "German"])
        # files in another language than the chosen one are not copied as if they were right
        self.assertEqual(inst.converted_state(conf)[1], "")
        for made, right in (("German 2", True), ("English", False), ("Chinese 3", False)):
            with open(os.path.join(self.out, ".stages", "language"), "w") as f:
                f.write(made + "\n")
            files, problem = inst.converted_state(conf)
            self.assertEqual(bool(files), right, made)
            self.assertEqual("German is chosen" in problem, not right)
        # the menu asks once, and again only from Settings
        class Menu(inst.UI):
            def __init__(self, conf, answer):
                self.conf, self.answer, self.asked = conf, answer, []
            def choose(self, title, items, text="", footer=""):
                self.asked.append([v for _, v in items])
                return self.answer
        with mock.patch.object(inst, "save_conf"):
            m = Menu({"data": data, "out": self.out, "lang": ""}, "Turkish")
            self.assertTrue(m.ask_language() and m.ask_language())
            self.assertEqual((m.asked, m.conf["lang"]), ([["English", "German", "Turkish"]], "Turkish"))
            m.answer = None  # gone back: the choice stays
            self.assertFalse(m.ask_language(again=True))
            self.assertEqual(m.conf["lang"], "Turkish")

    def test_voice_archive_names(self):
        data = os.path.join(self.tmp, "Data")
        os.makedirs(data)
        for n in inst.NEEDED_GAME_FILES:
            open(os.path.join(data, n), "w").close()
        self.assertEqual(inst.check_skyrim(data), (False, "missing Skyrim - Voices.bsa"))
        for n in ("Skyrim - Voices.bsa", "Skyrim - Voices_de0.bsa", "Skyrim - Voices_German.bsa", "skyrim - voices_es.bsa"):
            p = os.path.join(data, n)
            open(p, "w").close()
            self.assertEqual(inst.check_skyrim(data), (True, data), n)
            os.remove(p)
        open(os.path.join(data, "Skyrim - VoicesExtra.bsa"), "w").close()  # only the add-ons' lines
        self.assertFalse(inst.check_skyrim(data)[0])

    def test_clean_path(self):
        if inst.WINDOWS:
            # MSYS2's Python (the CI build's) writes paths with /
            self.assertEqual(inst.clean_path('"C:\\Program Files (x86)\\Steam"').replace("/", "\\"), "C:\\Program Files (x86)\\Steam")
            self.assertEqual(inst.clean_path("E:").replace("/", "\\"), "E:\\")
        else:
            self.assertEqual(inst.clean_path("'/Volumes/PS Vita'"), "/Volumes/PS Vita")
            self.assertEqual(inst.clean_path("/Volumes/PS\\ Vita"), "/Volumes/PS Vita")


if __name__ == "__main__":
    unittest.main()
