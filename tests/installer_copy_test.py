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
        self.drive = None
        self.vpk = inst.find_vpk
        inst.find_vpk = lambda: ""  # no VPK in this test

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

    def test_clean_path(self):
        if inst.WINDOWS:
            self.assertEqual(inst.clean_path('"C:\\Program Files (x86)\\Steam"'), "C:\\Program Files (x86)\\Steam")
            self.assertEqual(inst.clean_path("E:"), "E:\\")
        else:
            self.assertEqual(inst.clean_path("'/Volumes/PS Vita'"), "/Volumes/PS Vita")
            self.assertEqual(inst.clean_path("/Volumes/PS\\ Vita"), "/Volumes/PS Vita")


if __name__ == "__main__":
    unittest.main()
