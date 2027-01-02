"""Run the package menu and mount tests on Linux with Python 3 and a C11 compiler."""
from pathlib import Path
from struct import pack
from subprocess import run
from tempfile import TemporaryDirectory
from zlib import crc32
import os
import sys

ROOT = Path(__file__).resolve().parents[1]
SRC = ROOT.parents[1]


def asset(mods, name, key, needs=b"", conflict=b"", flags=0, title=b"UnlistedText", preview=False):
    tex = pack("<4sHHHHBBBBHHII", b"OSKT", 1, 0, 1, 1, 1, 6, 0, 0, 1, 1, 128, 4)
    payload = (pack("<4sHHIIQ", b"OSKP", 1, 64, 1, 0, 256).ljust(64, b"\0")
               + tex.ljust(192, b"\0") + pack("<QQIIHHI", key, 64, 132, 132, 2, 0, 0xffffffff))
    at = 0
    if preview:
        at = len(payload)
        head = pack("<4sHH6I", b"OSTT", 1, 64, 1, 64, 112, 4, 16, 1).ljust(64, b"\0")
        entry = pack("<QQIIIIHHHBBBBBBI", key, 64, 132, 0, 4, 4, 1, 1, 0, 1, 6, 0, 0, 0, 1, 128)
        payload = payload[:192]+b"RGBA"+payload[196:]+head+entry+b"RGBA"
    meta = pack("<48s16s128s32s32s32s32sI", title, b"1", b"UnlistedDescription",
                needs, b"", conflict, b"", flags)
    tail = pack("<8sHHIIII32s", b"OSMOD2", 2, 6 if preview else 1, len(payload), crc32(payload),
                at, len(payload)-at if preview else 0, name.encode())
    dest = mods / (name + ".osmod")
    dest.write_bytes(payload + meta + tail + pack("<I", crc32(meta + tail)))
    return dest


def main():
    if not __debug__:
        sys.exit("Run without -O for assertions")
    with TemporaryDirectory() as tmp:
        work = Path(tmp)
        mods, user = work/"mods", work/"user"
        mods.mkdir()
        user.mkdir()
        exe = work/"runner"
        options = ["-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-no-pie"] if "--sanitize" in sys.argv else []
        run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", *options,
             "-I", SRC/"engine", "-I", SRC/"shared/include", '-DOM_DIR="mods/"', '-DOM_USER="user/"',
             ROOT/"tests/menu.c", SRC/"engine/app/vita/osmod.c", "-o", exe], check=True)
        prefs = user/"osmod-review.ini"
        allow = mods/"approved.txt"
        other = user/"unrelated.ini"
        other.write_text("unchanged\n")
        for i in range(100):
            asset(mods, f"Unlisted{i}", i+10)
        forbidden = ("Unlisted", "OtherLabel")

        def test(action, need=()):
            out = run([exe, action], cwd=work, text=True, stdout=-1, check=True).stdout
            assert all(word in out for word in need), out
            for word in forbidden:
                assert word not in out
                for p in user.iterdir():
                    assert word not in p.read_text()
            assert other.read_text() == "unchanged\n"

        def pins(*files, fail=False):
            result = run([sys.executable, "-B", ROOT/"approve.py", *files], capture_output=True)
            if fail:
                assert result.returncode and not result.stdout
            else:
                assert not result.returncode, result.stderr
                allow.write_bytes(result.stdout)

        test("off")
        assert not prefs.exists()
        a = asset(mods, "BasePack", 1)
        b = asset(mods, "Overlay", 2, needs=b"BasePack")
        pins(a)
        inputs = [
            "app/vita/osmod.c", "asset/asset_shim.c", "asset/pak.c", "asset/pak_ahead.c",
            "platform/host/file_host.c", "platform/host/thread_host.c",
            "platform/host/platform_host.c", "platform/host/vmem_host.c", "platform/vmem.c",
            "core/host/os_host.c", "core/heap.c", "core/log.c", "core/profile.c",
            "core/mem.c", "core/math.c",
        ]
        mount = work/"mount"
        run([os.getenv("CC", "cc"), "-std=gnu11", "-O1", *options, "-I.", "-Iengine",
             "-Ishared/include", "-D_GNU_SOURCE", "-DOSK_HOST", '-DOM_DIR="mods/"',
             '-DOM_USER="user/"', "-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections",
             ROOT/"tests/mount.c", *("engine/"+path for path in inputs), "-lm", "-lpthread",
             "-ldl", "-o", mount], cwd=SRC, check=True)
        for dest in ["early.osk", "late.osk"]:
            (work/dest).write_bytes(a.read_bytes()[:-388])
        run([mount], cwd=work, check=True)
        test("choose", ["BasePack", "Checking BasePack"])
        assert prefs.read_text() == "BasePack=1\n"
        test("skip", ["Check cancelled."])
        assert prefs.read_text() == "BasePack=1\n"
        print("PASS   Unlisted files, menu selection, cancel and skip")
        pins(a, b)
        test("all", ["BasePack", "Overlay"])
        assert prefs.read_text() == "BasePack=1\nOverlay=1\n"
        pins(a, a, fail=True)
        asset(mods, "BasePack", 1, title=b"OtherLabel")
        test("bad")
        asset(mods, "BasePack", 1, flags=1)
        pins(a, fail=True)
        bad = a.read_bytes()
        allow.write_text(f"BasePack {int.from_bytes(bad[-4:], 'little'):08x}\nOverlay 00000000\n")
        test("bad")
        allow.write_text("BasePack 00000000\nBASEPACK 00000000\n")
        test("off")
        asset(mods, "BasePack", 1)
        pins(a, b)
        duplicate = mods/"basepack.osmod"
        if not duplicate.exists():
            duplicate.write_bytes(a.read_bytes())
            test("bad")
            duplicate.unlink()
        data = bytearray(b.read_bytes())
        data[192] ^= 1
        b.write_bytes(data)
        pins(b, fail=True)
        test("crc")
        print("PASS   Metadata pins, unsupported flags, duplicate IDs and failed checksums")
        asset(mods, "BasePack", 1)
        asset(mods, "Overlay", 1)
        pins(a, b)
        test("clash")
        asset(mods, "Overlay", 2, conflict=b"BasePack")
        pins(a, b)
        test("clash")
        asset(mods, "BasePack", 1, conflict=b"Overlay")
        asset(mods, "Overlay", 2)
        pins(a, b)
        test("clash")
        print("PASS   Dependencies, overlapping keys, declared conflicts and atomic selection")

        pins(asset(mods, "Preview", 3, preview=True))
        test("preview")
        packs = [asset(mods, f"Pack{i}", 100+i) for i in range(33)]
        pins(*packs[:32])
        test("limit")
        pins(*packs, fail=True)
        print("PASS   Preview merge and 32-package boundary")


if __name__ == "__main__":
    main()
