#!/usr/bin/env python3
"""OpenSK-Vita installer: converts your copy of Skyrim and puts the game on your PS Vita.

  python3 scripts/opensk_install.py            the menu (a text interface in the terminal)
  python3 scripts/opensk_install.py status     what is ready and what is missing
  python3 scripts/opensk_install.py convert    convert the game (resumes an interrupted run)
  python3 scripts/opensk_install.py copy       copy the VPK and the converted files to a Vita in USB mode
  python3 scripts/opensk_install.py verify     read every copied file back from the Vita and compare it
  python3 scripts/opensk_install.py clean      remove test / benchmark switch files from the Vita (asks first)

Options for the commands: --data DIR (Skyrim's Data folder), --lang LANGUAGE (when Skyrim has several), --out DIR (converted
files), --vita /Volumes/NAME (Windows: --vita E:), --no-extra-voices, --yes (do not ask). Settings are kept in ~/.opensk/installer.json.

Runs on macOS, Windows and Linux. Only the Python standard library is used (on Windows the menu also needs the
windows-curses package, which the Windows release carries). The converted files are made from your own copy of the
game: they are for your own use and must never be shared.
"""
import argparse
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import threading
import time
from collections import deque

try:
    import curses
except ImportError:  # Windows without windows-curses: the plain commands still work
    curses = None
try:
    import fcntl
except ImportError:  # Windows
    fcntl = None

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import convert_all  # noqa: E402  (scripts/convert_all.py: Steam and ffmpeg lookup shared with the conversion)

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
WINDOWS = os.name == "nt"
EXE = convert_all.EXE
HOST = "PC" if WINDOWS else ("Mac" if sys.platform == "darwin" else "computer")
FILE_MANAGER = "File Explorer" if WINDOWS else ("Finder" if sys.platform == "darwin" else "the file manager")
FFMPEG_HOW = ("winget install Gyan.FFmpeg" if WINDOWS else
              "brew install ffmpeg" if sys.platform == "darwin" else "install ffmpeg with your package manager")
OK_MARK, BAD_MARK = ("√", "×") if WINDOWS else ("✔", "✘")  # the Windows console fonts have these
CONF_PATH = os.path.join(os.path.expanduser("~"), ".opensk", "installer.json")
TITLE_ID = "OSKV00001"
VITA_DIR = "ux0:data/opensk/"
NEEDED_GAME_FILES = ["Skyrim.esm", "Update.esm", "Skyrim - Meshes.bsa", "Skyrim - Textures.bsa", "Skyrim - Animations.bsa",
                     "Skyrim - Interface.bsa", "Skyrim - Misc.bsa", "Skyrim - Sounds.bsa", "Update.bsa"]  # and the voices: convert_all.has_voices
PAK_EXT = (".osk", ".oswf", ".oswz", ".mp4")
# files the game keeps in its folder that are not test switches
KEEP_ON_VITA = {"log.txt", "data_root.txt", "opensk_manifest.txt"}
F_NOCACHE = getattr(fcntl, "F_NOCACHE", 48) if sys.platform == "darwin" else None
CHUNK = 4 << 20


# ------------------------------------------------------------------------------------------------------------ settings
def load_conf():
    try:
        with open(CONF_PATH) as f:
            c = json.load(f)
    except (OSError, ValueError):
        c = {}
    c.setdefault("data", "")
    c.setdefault("out", os.path.join(os.path.expanduser("~"), "OpenSK-Vita-install"))
    c.setdefault("extra_voices", True)
    c.setdefault("pvs", True)
    c.setdefault("vita", "")
    c.setdefault("lang", "")
    return c


def save_conf(c):
    os.makedirs(os.path.dirname(CONF_PATH), exist_ok=True)
    tmp = CONF_PATH + ".tmp"
    with open(tmp, "w") as f:
        json.dump(c, f, indent=2)
    os.replace(tmp, CONF_PATH)


def clean_path(p):
    """A path typed or dragged into the terminal: quotes, backslash escapes (not on Windows: there they separate
    folders), ~. "E:" alone is the root of that drive."""
    p = p.strip()
    if len(p) >= 2 and p[0] == p[-1] and p[0] in "'\"":
        p = p[1:-1]
    if WINDOWS:
        if re.match(r"^[A-Za-z]:$", p):
            p += "\\"
    else:
        p = re.sub(r"\\(.)", r"\1", p)
    return os.path.abspath(os.path.expanduser(p)) if p else ""


def human(n):
    for unit in ("B", "KB", "MB", "GB", "TB"):
        if abs(n) < 1024 or unit == "TB":
            return f"{n:.0f} {unit}" if unit == "B" else f"{n:.1f} {unit}"
        n /= 1024.0
    return str(n)


def hms(s):
    s = int(s)
    return f"{s // 3600}:{s // 60 % 60:02d}:{s % 60:02d}" if s >= 3600 else f"{s // 60}:{s % 60:02d}"


# ------------------------------------------------------------------------------------------------------------ finding things
def find_vpk():
    for p in (os.path.join(ROOT, "OpenSKVita.vpk"), os.path.join(ROOT, "build", "vita", "engine", "app", "OpenSKVita.vpk")):
        if os.path.isfile(p):
            return p
    return ""


def release_version():
    for p in (os.path.join(ROOT, "VERSION"),):
        try:
            with open(p) as f:
                return f.read().strip()
        except OSError:
            pass
    try:
        return "dev " + subprocess.check_output(["git", "-C", ROOT, "rev-parse", "--short", "HEAD"], text=True,
                                                stderr=subprocess.DEVNULL).strip()
    except (OSError, subprocess.CalledProcessError):
        return "dev"


def skyrim_candidates():
    """Skyrim Data folders in the Steam libraries (on Windows found through the registry)"""
    return [p for p in convert_all.skyrim_data_candidates() if os.path.isfile(os.path.join(p, "Skyrim.esm"))]


def check_skyrim(path):
    """(ok, message)"""
    if not path:
        return False, "not chosen"
    if not os.path.isdir(path):
        return False, f"{path} does not exist"
    if os.path.isfile(os.path.join(path, "Data", "Skyrim.esm")):
        return False, "choose the Data folder inside it: " + os.path.join(path, "Data")
    missing = [f for f in NEEDED_GAME_FILES if not os.path.isfile(os.path.join(path, f))]
    if not convert_all.has_voices(path):
        missing.append("Skyrim - Voices.bsa")
    if missing:
        if "Skyrim.esm" in missing:
            return False, "no Skyrim.esm here: this is not Skyrim's Data folder"
        return False, "missing " + ", ".join(missing)
    if os.path.isfile(os.path.join(path, "SkyrimSE.exe")) or os.path.isfile(os.path.join(path, "..", "SkyrimSE.exe")):
        return False, "this is Skyrim Special Edition; OpenSK-Vita needs the 2011 game (Legendary Edition data)"
    return True, path


def language(conf):
    """(the language to convert, those this copy of Skyrim has): the player's choice, or the only one there is; "" = to be chosen"""
    found = convert_all.found_languages(conf["data"]) if conf["data"] else []
    for x in found:
        if x.lower() == conf.get("lang", "").lower():
            return x, found
    return (found[0] if len(found) == 1 else ""), found


def converted_language(out):
    """The language the converted files are in, or "" when nothing says"""
    try:
        with open(os.path.join(out, ".stages", "language")) as f:
            return (f.read().split() or [""])[0]  # "Chinese 3": the number is the way its texts are written
    except OSError:
        return ""


def find_ffmpeg():
    return convert_all.find_ffmpeg()


def winget():
    """winget (Windows 10 1809+ and 11) when it is there, for installing ffmpeg from the menu"""
    return shutil.which("winget") if WINDOWS else None


def install_ffmpeg_winget():
    """(ok, output)"""
    try:
        p = subprocess.run([winget(), "install", "--exact", "--id", "Gyan.FFmpeg", "--accept-source-agreements",
                            "--accept-package-agreements"], capture_output=True, text=True,
                           encoding="utf-8", errors="replace", timeout=1800)
        text = (p.stdout + p.stderr).strip()
        return bool(find_ffmpeg()), text
    except (OSError, subprocess.SubprocessError) as e:
        return False, str(e)


def converters_ready():
    if os.path.isfile(os.path.join(ROOT, "bin", "osk-mesh" + EXE)):
        return True, os.path.join(ROOT, "bin")
    b = os.path.join(ROOT, "build", "host", "tools", "oskc")
    if os.path.isfile(os.path.join(b, "osk-mesh" + EXE)):
        return True, b
    if os.path.isfile(os.path.join(ROOT, "CMakePresets.json")):
        return True, "built on first use (cmake --preset host)"
    return False, "missing: bin/ is not next to this script"


MANIFEST = "opensk_manifest.txt"


def read_manifest(out):
    """({name: size}, complete) from OUT/opensk_manifest.txt, or (None, False) when nothing has been converted."""
    try:
        with open(os.path.join(out, MANIFEST)) as f:
            lines = f.read().splitlines()
    except OSError:
        return None, False
    files, complete = {}, False
    for line in lines:
        parts = line.split()
        if len(parts) == 3 and parts[0] in ("file", "extra"):  # extra: what the game does not ask for
            files[parts[1]] = int(parts[2])
        elif parts[:2] == ["complete", "yes"]:
            complete = True
    return (files or None), complete


def manifest_state(out):
    """(files or None, problem or ''): files only when everything the game needs is converted, unchanged and in the
    formats this version's game reads"""
    files, complete = read_manifest(out)
    if not files or not complete:
        stages = os.path.join(out, ".stages")
        n = len(os.listdir(stages)) if os.path.isdir(stages) else 0
        if n:
            return None, f"not finished ({n} stages done): convert again to finish"
        return None, "not converted yet"
    for name, size in files.items():
        p = os.path.join(out, name)
        if not os.path.isfile(p) or os.path.getsize(p) != size:
            return None, f"{name} changed or is missing: convert again"
    old = convert_all.outdated_stages(out)
    if old:
        return None, (f"outdated: made by an older version ({len(old)} of {len(convert_all.STAGES)} parts). Convert "
                      "again to update them; the others are kept")
    return files, ""


def converted_state(conf):
    """manifest_state, and in the language that was chosen"""
    files, problem = manifest_state(conf["out"])
    want, have = language(conf)[0], converted_language(conf["out"])
    if files and want and have and want.lower() != have.lower():
        return None, f"in {have}, and {want} is chosen: convert again"
    return files, problem


def optional_pending(out):
    """the optional stages that have not run (pvs)"""
    return [] if os.path.isfile(os.path.join(out, ".stages", "pvs.done")) else ["pvs"]


def looks_like_ux0(v):
    return os.path.isdir(os.path.join(v, "data")) and (os.path.isdir(os.path.join(v, "app"))
                                                       or os.path.exists(os.path.join(v, "id.dat"))
                                                       or os.path.isdir(os.path.join(v, "license")))


def windows_drives():
    """Drive roots worth looking at for a Vita: removable and fixed disks other than the system drive (no network,
    CD or empty card-reader drives, which can stall or ask for a disk)."""
    import ctypes
    k32 = ctypes.windll.kernel32
    k32.SetErrorMode(0x0001 | 0x8000)  # SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX: no "insert a disk" boxes
    mask = k32.GetLogicalDrives()
    system = os.environ.get("SystemDrive", "C:").upper()
    out = []
    for i in range(26):
        if not mask & (1 << i):
            continue
        root = chr(65 + i) + ":\\"
        if root[:2].upper() == system:
            continue
        if k32.GetDriveTypeW(ctypes.c_wchar_p(root)) in (2, 3):  # DRIVE_REMOVABLE, DRIVE_FIXED
            out.append(root)
    return out


def find_vitas():
    """Mounted volumes that look like a Vita's ux0 (VitaShell: SELECT -> USB, 'ux0:'): /Volumes/NAME on macOS, a drive
    letter on Windows."""
    if WINDOWS:
        try:
            return [v for v in windows_drives() if looks_like_ux0(v)]
        except (OSError, AttributeError):
            return []
    roots = ["/Volumes"]
    user = os.environ.get("USER", "")
    roots += [f"/media/{user}", f"/run/media/{user}"]
    out = []
    for r in roots:
        try:
            names = sorted(os.listdir(r))
        except OSError:
            continue
        for n in names:
            v = os.path.join(r, n)
            if looks_like_ux0(v):
                out.append(v)
    return out


def vita_target(vol):
    """(host folder for the data on that card, 'ux0:...' name, how it was chosen). Follows an existing data_root.txt."""
    default = os.path.join(vol, "data", "opensk")
    try:
        with open(os.path.join(default, "data_root.txt")) as f:
            root = f.read().strip()
    except OSError:
        root = ""
    m = re.match(r"^ux0:/?(.*?)/?$", root)
    if root and m and m.group(1):
        return os.path.join(vol, m.group(1)), "ux0:" + m.group(1) + "/", "data_root.txt"
    return default, VITA_DIR, "default"


def same_file(a, b, size):
    """Cheap equality test as scripts/stage_vita_hw.sh: same size, and the small files in full, big ones first + last MB
    (the pak index is at the end; re-laid-out paks keep their size). A big file whose source is newer than the copy on the
    card counts as changed without being read: a pak converted again can keep its size and both ends while its middle
    differs, and a copy is always written after the source it was made from (2026-12-25: two stale paks were kept)."""
    try:
        if os.path.getsize(b) != size:
            return False
        if size >= 16 << 20 and os.path.getmtime(a) > os.path.getmtime(b) + 2:  # exFAT times run to the even second
            return False
        with open(a, "rb") as fa, open(b, "rb") as fb:
            if size < 16 << 20:
                while True:
                    x, y = fa.read(CHUNK), fb.read(CHUNK)
                    if x != y:
                        return False
                    if not x:
                        return True
            if fa.read(1 << 20) != fb.read(1 << 20):
                return False
            fa.seek(-(1 << 20), 2)
            fb.seek(-(1 << 20), 2)
            return fa.read() == fb.read()
    except OSError:
        return False


class UncachedReaderWin:
    """Windows: a file read with FILE_FLAG_NO_BUFFERING, past the system's file cache (sector-aligned reads into a
    page-aligned buffer)."""

    def __init__(self, path):
        import ctypes
        from ctypes import wintypes
        self.ct, self.k32 = ctypes, ctypes.WinDLL("kernel32", use_last_error=True)
        self.k32.CreateFileW.restype = wintypes.HANDLE
        self.k32.CreateFileW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, wintypes.LPVOID,
                                         wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE]
        self.k32.ReadFile.argtypes = [wintypes.HANDLE, wintypes.LPVOID, wintypes.DWORD,
                                      ctypes.POINTER(wintypes.DWORD), wintypes.LPVOID]
        self.k32.SetFilePointerEx.argtypes = [wintypes.HANDLE, ctypes.c_longlong, wintypes.LPVOID, wintypes.DWORD]
        self.k32.VirtualAlloc.restype = wintypes.LPVOID
        self.k32.VirtualAlloc.argtypes = [wintypes.LPVOID, ctypes.c_size_t, wintypes.DWORD, wintypes.DWORD]
        self.k32.VirtualFree.argtypes = [wintypes.LPVOID, ctypes.c_size_t, wintypes.DWORD]
        self.k32.CloseHandle.argtypes = [wintypes.HANDLE]
        # GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, OPEN_EXISTING, FILE_FLAG_NO_BUFFERING | SEQUENTIAL_SCAN
        h = self.k32.CreateFileW(os.path.abspath(path), 0x80000000, 0x3, None, 3, 0x20000000 | 0x08000000, None)
        if h is None or h == wintypes.HANDLE(-1).value:
            raise OSError(ctypes.get_last_error(), ctypes.FormatError(ctypes.get_last_error()), path)
        self.h = h
        self.buf = self.k32.VirtualAlloc(None, CHUNK, 0x3000, 0x04)  # MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE

    def read(self, off):
        """CHUNK bytes from off (a multiple of CHUNK), fewer at the end"""
        ct = self.ct
        if not self.k32.SetFilePointerEx(self.h, off, None, 0):
            raise OSError(ct.get_last_error(), ct.FormatError(ct.get_last_error()))
        got = ct.c_ulong(0)
        if not self.k32.ReadFile(self.h, self.buf, CHUNK, ct.byref(got), None):
            raise OSError(ct.get_last_error(), ct.FormatError(ct.get_last_error()))
        return ct.string_at(self.buf, got.value)

    def close(self):
        self.k32.CloseHandle(self.h)
        self.k32.VirtualFree(self.buf, 0, 0x8000)  # MEM_RELEASE


def pread_exact(fd, n, off):
    """The n bytes at off, or what is left of the file. A read of a card can come back short without the file ending, and
    comparing a short read against a full one reports a difference that is not there (2026-12-25: two good paks called
    bad, each at a chunk boundary)."""
    out = b""
    while len(out) < n:
        part = os.pread(fd, n - len(out), off + len(out))
        if not part:
            break
        out += part
    return out


def compare_uncached_win(card, src):
    try:
        a = UncachedReaderWin(card)
    except OSError as e:
        return f"cannot open: {e.strerror}"
    try:
        with open(src, "rb") as b:
            size, want = os.path.getsize(card), os.fstat(b.fileno()).st_size
            if size != want:
                return f"size {size}, should be {want}"
            off = 0
            while off < size:
                try:
                    x = a.read(off)
                except OSError as e:
                    return f"read error near byte {off}: {e.strerror}"
                y = b.read(len(x)) if x else b""
                if x != y:
                    return f"differs near byte {off}"
                if not x:
                    return "file ended early"
                off += len(x)
            return ""
    finally:
        a.close()


def compare_uncached(card, src):
    """'' when equal, else what is wrong. The card side is read past the computer's file cache (macOS F_NOCACHE,
    Windows FILE_FLAG_NO_BUFFERING, Linux: the cached pages dropped first): right after a copy a plain compare would be
    answered from memory (scripts/verify_vita_card.py)."""
    if WINDOWS:
        return compare_uncached_win(card, src)
    try:
        a = os.open(card, os.O_RDONLY)
    except OSError as e:
        return f"cannot open: {e.strerror}"
    b = os.open(src, os.O_RDONLY)
    try:
        for fd in (a, b):
            try:
                if F_NOCACHE is not None:
                    fcntl.fcntl(fd, F_NOCACHE, 1)
                elif hasattr(os, "posix_fadvise"):
                    os.posix_fadvise(fd, 0, 0, os.POSIX_FADV_DONTNEED)
            except OSError:
                pass
        size, want = os.fstat(a).st_size, os.fstat(b).st_size
        if size != want:
            return f"size {size}, should be {want}"
        off = 0
        while off < size:
            try:
                x = pread_exact(a, CHUNK, off)
            except OSError as e:
                return f"read error near byte {off}: {e.strerror}"
            y = pread_exact(b, CHUNK, off)
            if x != y:
                return f"differs near byte {off}"
            if not x:
                return "file ended early"
            off += len(x)
        return ""
    finally:
        os.close(a)
        os.close(b)


OLD_KEEP = {"pvs.osk", "intro.mp4"}  # an optional stage's output: still right when that stage is turned off later


def vita_leftovers(vol, current=None):
    """Test / benchmark switch files on the card: everything in the game's folders that is not a data file, the log,
    data_root.txt or a folder (saves/ is never touched). With current (the converted files), also the data files in the
    game's data folder that this conversion no longer makes: the game would still load them. Returns
    [(host path, shown name)]."""
    folders = [os.path.join(vol, "data", "opensk")]
    tgt = vita_target(vol)[0]
    if tgt not in folders:
        folders.append(tgt)
    out = []
    for d in folders:
        try:
            names = sorted(os.listdir(d))
        except OSError:
            continue
        for n in names:
            p = os.path.join(d, n)
            if n.startswith(".") or n.endswith(".part"):
                if n.endswith(".part"):
                    out.append((p, os.path.relpath(p, vol)))
                continue
            if n.endswith(PAK_EXT):
                if current and d == tgt and n not in current and n not in OLD_KEEP and os.path.isfile(p):
                    out.append((p, os.path.relpath(p, vol) + "   (old game data, no longer made)"))
                continue
            if os.path.isdir(p) or n in KEEP_ON_VITA:
                continue
            out.append((p, os.path.relpath(p, vol)))
    link = os.path.join(vol, "data", "opensk", "link", "on.txt")  # developer USB link (loads two modules at start)
    if os.path.isfile(link):
        out.append((link, os.path.relpath(link, vol)))
    return out


# ------------------------------------------------------------------------------------------------------------ jobs
def convert_options(conf):
    o = ["--lang", language(conf)[0]] if language(conf)[0] else []
    if not conf.get("extra_voices", True):
        o.append("--no-extra-voices")
    if not conf.get("pvs", True):
        o += ["--skip", "pvs"]
    return o


def convert_cmd(*args):
    # -X utf8: also where the environment is ignored (Windows' embeddable Python)
    return [sys.executable, "-X", "utf8", os.path.join(ROOT, "scripts", "convert_all.py"), *args]


def child_env():
    """the conversion speaks UTF-8 on every system (Windows paths with letters outside the code page)"""
    env = dict(os.environ)
    env["PYTHONUTF8"] = "1"
    env["PYTHONIOENCODING"] = "utf-8"
    return env


class ConvertJob:
    """scripts/convert_all.py in its own process group; its @@ lines become the state the menu draws."""

    def __init__(self, conf, redo=""):
        self.conf = conf
        self.lines = deque(maxlen=400)
        self.stages = []          # [name, text, state]  state: wait / run / done / skip / fail
        self.total = 0
        self.current = ""
        self.result = None        # None running, "ok", "fail", "cancelled"
        self.fail_log = ""
        self.t0 = time.time()
        self.stage_t0 = time.time()
        cmd = convert_cmd("--data", conf["data"], "--out", conf["out"])
        cmd += convert_options(conf)
        if redo:
            cmd += ["--redo", redo]
        try:
            listing = subprocess.check_output(convert_cmd("--list"), text=True, encoding="utf-8", env=child_env())
            for line in listing.splitlines():
                name, _, text = line.partition(" ")
                if name == "pvs" and not conf.get("pvs", True):
                    continue
                self.stages.append([name, text.strip(), "wait"])
        except (OSError, subprocess.CalledProcessError):
            pass
        group = ({"creationflags": subprocess.CREATE_NEW_PROCESS_GROUP} if WINDOWS else {"start_new_session": True})
        self.proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, bufsize=1,
                                     encoding="utf-8", errors="replace", env=child_env(), **group)
        threading.Thread(target=self._read, daemon=True).start()

    def _stage(self, name):
        for s in self.stages:
            if s[0] == name:
                return s
        s = [name, name, "wait"]
        self.stages.append(s)
        return s

    def _read(self):
        for line in self.proc.stdout:
            line = line.rstrip("\r\n")
            if line.startswith("@@ "):
                p = line.split(" ", 5)
                kind = p[1] if len(p) > 1 else ""
                if kind == "BEGIN":
                    self.total = int(p[2])
                elif kind == "STAGE" and len(p) >= 5:
                    self.current = p[4]
                    self._stage(p[4])[2] = "run"
                    self.stage_t0 = time.time()
                elif kind in ("DONE", "SKIP") and len(p) >= 3:
                    self._stage(p[2])[2] = "done" if kind == "DONE" else "skip"
                elif kind == "FAIL" and len(p) >= 3:
                    self._stage(p[2])[2] = "fail"
                    self.fail_log = p[3] if len(p) > 3 else ""
                elif kind == "END":
                    self.result = "ok" if len(p) > 2 and p[2] == "ok" else (self.result or "fail")
            else:
                self.lines.append(line)
        rc = self.proc.wait()
        if self.result is None:
            self.result = "ok" if rc == 0 else "fail"

    def cancel(self):
        if self.proc.poll() is None:
            try:
                if WINDOWS:  # the conversion and the converter it runs
                    subprocess.run(["taskkill", "/PID", str(self.proc.pid), "/T", "/F"], capture_output=True)
                else:
                    os.killpg(self.proc.pid, signal.SIGTERM)
            except OSError:
                pass
            self.result = "cancelled"

    def progress(self):
        done = sum(1 for s in self.stages if s[2] in ("done", "skip"))
        return done, len(self.stages) or self.total or 1


# Issue #231: the Vita copies picture and version out of the VPK when it installs one, to where USB does not reach.
LIVEAREA_NOTE = ("The LiveArea goes on showing the picture and the version of the VPK that was installed last: the Vita keeps its own copy "
                 "of them. To change that too, install ux0:OpenSKVita.vpk in VitaShell (saves and data stay). The version that really runs "
                 "is on the title screen and in the game's System page.")


class CopyJob:
    """Copies the VPK and every converted file that differs, then reads each copied file back from the card."""

    def __init__(self, conf, vol, files, update_eboot=False):
        self.conf, self.vol, self.files = conf, vol, files
        self.dest, self.dest_name, self.how = vita_target(vol)
        self.update_eboot = update_eboot
        self.log = deque(maxlen=200)
        self.state = "planning"
        self.result = None
        self.error = ""
        self.done_bytes = self.total_bytes = 0
        self.current = ""
        self.copied = []
        self.cancelled = False
        self.t0 = time.time()
        threading.Thread(target=self._run, daemon=True).start()

    def _say(self, s):
        self.log.append(s)

    def plan(self):
        todo = []
        out = self.conf["out"]
        for name in sorted(self.files):
            self.current = name
            src = os.path.join(out, name)
            if not same_file(src, os.path.join(self.dest, name), self.files[name]):
                todo.append((src, os.path.join(self.dest, name), name))
        vpk = find_vpk()
        if vpk and not same_file(vpk, os.path.join(self.vol, "OpenSKVita.vpk"), os.path.getsize(vpk)):
            todo.append((vpk, os.path.join(self.vol, "OpenSKVita.vpk"), "OpenSKVita.vpk"))
        if vpk:
            eboot_dir = os.path.join(self.vol, "app", TITLE_ID)
            if self.update_eboot and os.path.isdir(eboot_dir):
                for name, data in vpk_app(vpk):  # eboot.bin last: a copy that stops half way leaves the old game whole
                    todo.append((data, os.path.join(eboot_dir, *name.split("/")), f"{name} (installed game)"))
        return todo

    def _copy(self, src, dst, label, data=None):
        part = dst + ".part"
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        with open(part, "wb") as fo:
            if data is not None:
                fo.write(data)
                self.done_bytes += len(data)
            else:
                with open(src, "rb") as fi:
                    while True:
                        if self.cancelled:
                            raise InterruptedError
                        b = fi.read(CHUNK)
                        if not b:
                            break
                        fo.write(b)
                        self.done_bytes += len(b)
            fo.flush()
            os.fsync(fo.fileno())
        os.replace(part, dst)

    def _run(self):
        try:
            self.state = "planning"
            self._say(f"Vita: {self.vol}  ->  {self.dest_name}")
            todo = self.plan()
            if self.update_eboot and find_vpk() and not any(isinstance(t[0], bytes) for t in todo):
                self._say("could not read the game from the VPK: install the VPK with VitaShell instead")
            sizes = [len(t[0]) if isinstance(t[0], bytes) else os.path.getsize(t[0]) for t in todo]
            need = used = 0  # the most room taken at any time: the old file goes only once its new one is complete
            for (_, dst, _), sz in zip(todo, sizes):
                need = max(need, used + sz)
                used += sz - (os.path.getsize(dst) if os.path.isfile(dst) else 0)
            free = shutil.disk_usage(self.vol).free
            if need > free - (64 << 20):
                raise RuntimeError(f"not enough space on the Vita: needs {human(need)} more, {human(free)} free")
            self.total_bytes = sum(sizes)
            skipped = len(self.files) - sum(1 for t in todo if t[2].endswith(PAK_EXT))
            self._say(f"{len(todo)} files to copy ({human(self.total_bytes)}), {skipped} already up to date")
            self.state = "copying"
            for (src, dst, label), sz in zip(todo, sizes):
                self.current = label
                self._copy(src, dst, label, data=src if isinstance(src, bytes) else None)
                self.copied.append((src, dst, label))
                self._say(f"copied {label} ({human(sz)})")
            if self.dest_name != VITA_DIR:
                self._say(f"the game reads its data from {self.dest_name} (data_root.txt)")
            self.state = "verifying"
            self.done_bytes, self.total_bytes = 0, sum(sz for (s, _, _), sz in zip(todo, sizes) if not isinstance(s, bytes))
            if not WINDOWS:  # every file was flushed to the card (fsync) as it was copied
                subprocess.run(["sync"], check=False)
            bad = []
            for src, dst, label in self.copied:
                if isinstance(src, bytes):
                    with open(dst, "rb") as f:
                        if f.read() != src:
                            bad.append(label)
                            self._say(f"BAD {label}: differs")
                    continue
                self.current = label
                why = compare_uncached(dst, src)
                self.done_bytes += os.path.getsize(src)
                if why:
                    bad.append(f"{label}: {why}")
                    self._say(f"BAD {label}: {why}")
            if bad:
                raise RuntimeError(f"{len(bad)} file(s) did not copy correctly: reconnect the Vita and copy again "
                                   "(good files are skipped). Do not start the game until this passes.")
            manifest = os.path.join(self.conf["out"], MANIFEST)  # last: the game takes it as word that the rest is there
            if os.path.isfile(manifest):
                with open(manifest, "rb") as f:
                    self._copy(None, os.path.join(self.dest, MANIFEST), MANIFEST, data=f.read())
            self.result = "ok"
            self._say("all copied files read back correctly" if todo else "everything is already on the Vita")
        except InterruptedError:
            self.result = "cancelled"
            self._say("stopped; copy again to continue (finished files are skipped)")
        except Exception as e:  # noqa: BLE001 - shown to the user
            self.result = "fail"
            self.error = str(e)
            self._say(f"error: {e}")
        finally:
            self.state = "finished"


class VerifyJob:
    """Reads every converted file back from the card and compares it with the computer's copy."""

    def __init__(self, conf, vol, files):
        self.conf, self.vol, self.files = conf, vol, files
        self.dest = vita_target(vol)[0]
        self.log = deque(maxlen=200)
        self.result = None
        self.done_bytes, self.total_bytes = 0, sum(files.values())
        self.current = ""
        self.bad = []
        self.cancelled = False
        self.t0 = time.time()
        threading.Thread(target=self._run, daemon=True).start()

    def _run(self):
        for name in sorted(self.files):
            if self.cancelled:
                self.result = "cancelled"
                return
            self.current = name
            why = compare_uncached(os.path.join(self.dest, name), os.path.join(self.conf["out"], name))
            self.done_bytes += self.files[name]
            if why:
                self.bad.append(name)
                self.log.append(f"BAD {name}: {why}")
        self.result = "fail" if self.bad else "ok"
        self.log.append(f"{len(self.files) - len(self.bad)} good, {len(self.bad)} bad")


def vpk_member(vpk, name):
    import zipfile
    try:
        with zipfile.ZipFile(vpk) as z:
            return z.read(name)
    except (OSError, KeyError, zipfile.BadZipFile):
        return None


def vpk_app(vpk):
    """[(name, contents)] of the program in the VPK, eboot.bin last; [] when it cannot be read"""
    import zipfile
    try:
        with zipfile.ZipFile(vpk) as z:
            names = [n for n in z.namelist() if not n.endswith("/") and ".." not in n and n != "eboot.bin"]
            return [(n, z.read(n)) for n in names + ["eboot.bin"]]
    except (OSError, KeyError, zipfile.BadZipFile):
        return []


def vpk_build(vpk):
    """The build id inside eboot.bin (the engine logs it), or ''."""
    data = vpk_member(vpk, "eboot.bin") if vpk else None
    if not data:
        return ""
    m = re.search(rb"OpenSK[^\0]{0,40}?build ([0-9a-f]{7,10}\+?)", data)
    return m.group(1).decode() if m else ""


# ------------------------------------------------------------------------------------------------------------ status
def status(conf):
    """[(label, ok, text)]"""
    rows = []
    ok, msg = check_skyrim(conf["data"])
    rows.append(("Skyrim data", ok, msg))
    if ok:
        lang, found = language(conf)
        others = [x for x in found if x != lang]
        if not found:
            rows.append(("Language", False, "no texts found: Skyrim's Strings folder has no Skyrim_<language>.STRINGS"))
        elif lang:
            rows.append(("Language", True, lang + (f" (also there: {', '.join(others)}; Settings changes it)" if others else "")))
        else:
            rows.append(("Language", False, f"{', '.join(found)} found: Convert asks which one"))
    ff = find_ffmpeg()
    rows.append(("ffmpeg", bool(ff), ff or f"not found: {FFMPEG_HOW} (needed for music and voices)"))
    ok, msg = converters_ready()
    rows.append(("Converters", ok, msg))
    files, problem = converted_state(conf)
    if files:
        extra = ""
        if conf.get("pvs", True) and optional_pending(conf["out"]):
            extra = " (city visibility not made yet: optional, Convert adds it)"
        rows.append(("Converted", True, f"{len(files)} files, {human(sum(files.values()))} in {conf['out']}{extra}"))
    else:
        rows.append(("Converted", False, f"{problem} ({conf['out']})"))
    vpk = find_vpk()
    rows.append(("Game (VPK)", bool(vpk), vpk or "missing: OpenSKVita.vpk is not next to this installer "
                                                "(from a checkout: cmake --build --preset vita)"))
    vitas = find_vitas()
    if conf.get("vita") in vitas:
        vitas.remove(conf["vita"])
        vitas.insert(0, conf["vita"])
    if vitas:
        v = vitas[0]
        free = shutil.disk_usage(v).free
        name = vita_target(v)[1]
        inst = "game installed" if os.path.isdir(os.path.join(v, "app", TITLE_ID)) else "game not installed yet"
        rows.append(("Vita", True, f"{v} ({human(free)} free, data -> {name}, {inst})"))
    else:
        rows.append(("Vita", False, "not connected: VitaShell, press SELECT, choose ux0: (USB cable)"))
    return rows


# ------------------------------------------------------------------------------------------------------------ the text interface
INSTALL_HELP = f"""\
What you need
  - A PS Vita that runs homebrew (HENkaku / h-encore / Enso) with VitaShell.
  - Skyrim (2011) on this {HOST} (Steam). Special Edition does not work.
  - ffmpeg ({FFMPEG_HOW}) for music and voices.
  - About 17 GB free on the {HOST} while converting, about 7 GB free on the Vita's memory card.

Steps
  1. Convert the game (menu 4). It reads your Skyrim files and never changes them. Everything the game needs takes
     about 10-15 minutes; the optional last stage (city visibility, faster walled cities) takes about 1-2 hours more.
     You can stop any time (q) and continue later; once that last stage has started you can already copy.
  2. On the Vita open VitaShell, press SELECT and choose "ux0:" to connect it over USB. Plug the cable into the
     {HOST}{" (the Vita shows up as a drive, for example E:)" if WINDOWS else ""}.
  3. Copy to the Vita (menu 5). The VPK goes to ux0:OpenSKVita.vpk, the converted files to ux0:data/opensk/.
     Each copied file is read back from the card and checked.
  4. In VitaShell press CIRCLE to leave USB mode. Find ux0:OpenSKVita.vpk, press CROSS and install it.
     You can delete the .vpk afterwards (it is only the installer package).
  5. Close VitaShell (hold PS, close it): a suspended app costs the game speed. Start OpenSK Vita from the
     LiveArea.

Updating
  Convert again (only what changed is redone) and copy again (only changed files are copied). When the game itself
  was installed before, "Copy" can also replace the program directly, so no VPK install is needed. The LiveArea then goes
  on showing the old version until the VPK is installed; the title screen and the System page show the one that runs.

If the game shows "app init failed"
  The converted files are not where the game looks. Run "Check the copy on the Vita" (menu 6). The game reads
  ux0:data/opensk/, or the folder named in ux0:data/opensk/data_root.txt.

Controls: left stick move, right stick look, CROSS use, SQUARE weapons, TRIANGLE jump, CIRCLE (hold) sprint,
L / R hands, SELECT menus, START journal / save. Full list: CONTROLS.md.
"""


class UI:
    def __init__(self, scr, conf):
        self.scr, self.conf = scr, conf
        self.version = release_version()
        curses.curs_set(0)
        curses.use_default_colors()
        for i, c in enumerate((curses.COLOR_GREEN, curses.COLOR_RED, curses.COLOR_YELLOW, curses.COLOR_CYAN), 1):
            curses.init_pair(i, c, -1)
        self.G, self.R, self.Y, self.C = (curses.color_pair(i) for i in range(1, 5))
        self.B = curses.A_BOLD
        scr.keypad(True)

    # ---- drawing helpers
    def put(self, y, x, s, attr=0):
        h, w = self.scr.getmaxyx()
        if 0 <= y < h and x < w:
            try:
                self.scr.addnstr(y, x, s, max(0, w - x - 1), attr)
            except curses.error:
                pass

    def frame(self, subtitle=""):
        self.scr.erase()
        h, w = self.scr.getmaxyx()
        self.put(0, 2, "OpenSK-Vita installer", self.B | self.C)
        self.put(0, max(26, w - len(self.version) - 3), self.version, curses.A_DIM)
        if subtitle:
            self.put(1, 2, subtitle, self.B)
        self.put(2, 2, "─" * max(0, w - 4), curses.A_DIM)
        return h, w

    def footer(self, text):
        h, w = self.scr.getmaxyx()
        self.put(h - 1, 2, text, curses.A_DIM)

    def bar(self, y, x, width, frac, attr=None):
        frac = max(0.0, min(1.0, frac))
        n = int(width * frac)
        self.put(y, x, "█" * n, attr if attr is not None else self.G)
        self.put(y, x + n, "░" * (width - n), curses.A_DIM)

    def wrap(self, text, width):
        out = []
        for para in text.split("\n"):
            while len(para) > width:
                cut = para.rfind(" ", 0, width)
                cut = cut if cut > 0 else width
                out.append(para[:cut])
                para = "  " + para[cut:].lstrip() if para.startswith("  ") else para[cut:].lstrip()
            out.append(para)
        return out

    def message(self, title, text, attr=0):
        """A page of text; any key returns. Scrolls with the arrow keys when long."""
        top = 0
        while True:
            h, w = self.frame(title)
            lines = self.wrap(text, w - 6)
            for i, line in enumerate(lines[top:top + h - 5]):
                self.put(4 + i, 3, line, attr)
            more = len(lines) > h - 5
            self.footer("↑/↓ scroll   any other key: back" if more else "press any key")
            self.scr.refresh()
            k = self.scr.getch()
            if more and k in (curses.KEY_DOWN, ord("j")):
                top = min(top + 1, len(lines) - (h - 5))
            elif more and k in (curses.KEY_UP, ord("k")):
                top = max(0, top - 1)
            elif more and k == curses.KEY_NPAGE:
                top = min(top + h - 6, max(0, len(lines) - (h - 5)))
            elif more and k == curses.KEY_PPAGE:
                top = max(0, top - (h - 6))
            elif k != curses.KEY_RESIZE:
                return

    def confirm(self, title, text, default=False):
        while True:
            h, w = self.frame(title)
            for i, line in enumerate(self.wrap(text, w - 6)[:h - 7]):
                self.put(4 + i, 3, line)
            self.footer(f"y = yes   n = no   (Enter = {'yes' if default else 'no'})")
            self.scr.refresh()
            k = self.scr.getch()
            if k in (ord("y"), ord("Y")):
                return True
            if k in (ord("n"), ord("N"), 27, ord("q")):
                return False
            if k in (10, 13, curses.KEY_ENTER):
                return default

    def ask(self, title, prompt, initial=""):
        """One line of text (paste or drag a folder from the file manager). Esc cancels -> None."""
        buf = list(initial)
        pos = len(buf)
        curses.curs_set(1)
        try:
            while True:
                h, w = self.frame(title)
                for i, line in enumerate(self.wrap(prompt, w - 6)):
                    self.put(4 + i, 3, line)
                y = 6 + len(self.wrap(prompt, w - 6))
                field = w - 8
                start = max(0, pos - field + 1)
                self.put(y, 3, "> ", self.B)
                self.put(y, 5, "".join(buf[start:start + field]), self.C)
                self.footer("Enter = OK   Esc = cancel   Ctrl-U = clear")
                self.scr.move(y, 5 + pos - start)
                self.scr.refresh()
                k = self.scr.get_wch()
                if k in ("\n", "\r", curses.KEY_ENTER):
                    return "".join(buf)
                if k == "\x1b":
                    return None
                if k in (curses.KEY_BACKSPACE, "\x7f", "\b"):
                    if pos > 0:
                        del buf[pos - 1]
                        pos -= 1
                elif k == curses.KEY_DC:
                    if pos < len(buf):
                        del buf[pos]
                elif k == curses.KEY_LEFT:
                    pos = max(0, pos - 1)
                elif k == curses.KEY_RIGHT:
                    pos = min(len(buf), pos + 1)
                elif k in (curses.KEY_HOME, "\x01"):
                    pos = 0
                elif k in (curses.KEY_END, "\x05"):
                    pos = len(buf)
                elif k == "\x15":
                    buf, pos = [], 0
                elif isinstance(k, str) and k.isprintable():
                    buf.insert(pos, k)
                    pos += 1
        finally:
            curses.curs_set(0)

    def choose(self, title, items, text="", footer="↑/↓ move   Enter choose   Esc back"):
        """items: [(label, value)] -> value or None"""
        sel = 0
        while True:
            h, w = self.frame(title)
            y = 4
            if text:
                for line in self.wrap(text, w - 6):
                    self.put(y, 3, line)
                    y += 1
                y += 1
            for i, (label, _) in enumerate(items):
                self.put(y + i, 3, ("› " if i == sel else "  ") + label, self.B | self.C if i == sel else 0)
            self.footer(footer)
            self.scr.refresh()
            k = self.scr.getch()
            if k in (curses.KEY_UP, ord("k")):
                sel = (sel - 1) % len(items)
            elif k in (curses.KEY_DOWN, ord("j")):
                sel = (sel + 1) % len(items)
            elif k in (10, 13, curses.KEY_ENTER):
                return items[sel][1]
            elif k in (27, ord("q")):
                return None

    # ---- the main menu
    MENU = [("1", "Check my setup", "check"), ("2", "Choose the Skyrim Data folder", "data"),
            ("3", "Choose where the converted files go", "out"), ("4", "Convert the game", "convert"),
            ("5", "Copy to the Vita (USB)", "copy"), ("6", "Check the copy on the Vita", "verify"),
            ("7", "Remove test and old files from the Vita", "clean"), ("8", "Settings", "settings"),
            ("9", "How to install and play", "help"), ("q", "Quit", "quit")]

    def main(self):
        if not self.conf["data"]:
            c = skyrim_candidates()
            if c:
                self.conf["data"] = c[0]
                save_conf(self.conf)
        sel = 0
        while True:
            rows = status(self.conf)
            h, w = self.frame()
            if h < 24 or w < 70:
                self.put(4, 2, f"Make the terminal window bigger (at least 70 x 24, now {w} x {h}).", self.Y)
                self.footer("q = quit")
                self.scr.refresh()
                if self.scr.getch() in (ord("q"), 27):
                    return
                continue
            y = 3
            for label, ok, text in rows:
                self.put(y, 3, OK_MARK if ok else BAD_MARK, self.G if ok else self.R)
                self.put(y, 5, f"{label:<12}", self.B)
                self.put(y, 18, text, 0 if ok else self.Y)
                y += 1
            y += 1
            hint = self.next_step(rows)
            if hint:
                self.put(y, 3, "Next: " + hint, self.C)
                y += 2
            for i, (key, label, _) in enumerate(self.MENU):
                a = self.B | self.C if i == sel else 0
                self.put(y + i, 3, f"{'›' if i == sel else ' '} {key}  {label}", a)
            self.footer("↑/↓ or number, Enter to choose, r to refresh, q to quit")
            self.scr.timeout(2000)  # refresh the status (Vita plugged in) every 2 s
            k = self.scr.getch()
            self.scr.timeout(-1)
            if k == -1 or k in (ord("r"), curses.KEY_RESIZE):
                continue
            if k in (curses.KEY_UP, ord("k")):
                sel = (sel - 1) % len(self.MENU)
                continue
            if k in (curses.KEY_DOWN, ord("j")):
                sel = (sel + 1) % len(self.MENU)
                continue
            action = None
            if k in (10, 13, curses.KEY_ENTER):
                action = self.MENU[sel][2]
            else:
                for i, (key, _, act) in enumerate(self.MENU):
                    if k == ord(key):
                        sel, action = i, act
            if action == "quit" or k == 27:
                return
            if action:
                getattr(self, "do_" + action)()

    def next_step(self, rows):
        st = {label: ok for label, ok, _ in rows}
        if not st["Skyrim data"]:
            return "choose your Skyrim Data folder (2)."
        if not st["ffmpeg"]:
            if winget():
                return "install ffmpeg: choose Convert (4) and it offers to install it."
            return f"install ffmpeg ({'Terminal: ' if sys.platform == 'darwin' else ''}{FFMPEG_HOW}), then press r."
        if not st["Converted"]:
            if any("outdated" in text for label, _, text in rows if label == "Converted"):
                return "convert again (4): this version needs newer files."
            return "convert the game (4)."
        if not st["Game (VPK)"]:
            return "this folder has no OpenSKVita.vpk."
        if not st["Vita"]:
            return "connect the Vita: VitaShell, SELECT, ux0:, then the USB cable."
        return "copy to the Vita (5), then install the VPK in VitaShell (9 explains)."

    # ---- actions
    def do_help(self):
        self.message("How to install and play", INSTALL_HELP)

    def do_check(self):
        rows = status(self.conf)
        lines = []
        for label, ok, text in rows:
            lines.append(f"{'OK     ' if ok else 'MISSING'}  {label}: {text}")
        free = shutil.disk_usage(os.path.dirname(self.conf["out"].rstrip("/")) or "/").free
        lines.append("")
        lines.append(f"Free space for the converted files: {human(free)} (a full conversion needs about 17 GB while it "
                     "runs, about 7 GB after)")
        cands = skyrim_candidates()
        if cands:
            lines.append("")
            lines.append("Skyrim installs found: " + ", ".join(cands))
        self.message("Check my setup", "\n".join(lines))

    def do_data(self):
        items = [(p, p) for p in skyrim_candidates()]
        items.append(("Type or drag a folder…", "__ask"))
        p = self.choose("Skyrim Data folder", items, "OpenSK-Vita reads Skyrim (2011) from its Data folder, the one with "
                        "Skyrim.esm and the 'Skyrim - *.bsa' archives. Nothing in it is changed.")
        if p == "__ask":
            p = self.ask("Skyrim Data folder", "Type the path of Skyrim's Data folder, or drag the folder from "
                         f"{FILE_MANAGER} into this window.", self.conf["data"])
            p = clean_path(p) if p else None
        if not p:
            return
        if os.path.isfile(os.path.join(p, "Data", "Skyrim.esm")):
            p = os.path.join(p, "Data")
        ok, msg = check_skyrim(p)
        if not ok:
            self.message("Skyrim Data folder", f"{p}\n\n{msg}", self.Y)
            return
        self.conf["data"] = p
        save_conf(self.conf)
        self.ask_language()

    def ask_language(self, again=False):
        """Which of the languages this copy of Skyrim has; asked once, or again from Settings. False = went back"""
        lang, found = language(self.conf)
        if not found or (lang and not again):
            return True
        x = self.choose("Language", [(f"{n}{'   (chosen now)' if n == lang else ''}", n) for n in found],
                        "The language of the texts, menus and signs, as this copy of Skyrim has them. Voices are those of its "
                        "voice archive." + ("" if len(found) > 1 else "\n\nThis copy has only this one. To add another, choose it for "
                                            "Skyrim in Steam (Properties, Language) and let Steam download it."))
        if not x:
            return False
        self.conf["lang"] = x
        save_conf(self.conf)
        return True

    def do_out(self):
        p = self.ask("Converted files", "Where should the converted files go? About 7 GB (17 GB free needed while "
                     "converting). Not inside the Skyrim folder.", self.conf["out"])
        if not p:
            return
        p = clean_path(p)
        data = self.conf["data"]
        if data and os.path.normcase(os.path.abspath(p) + os.sep).startswith(
                os.path.normcase(os.path.abspath(data).rstrip(os.sep) + os.sep)):
            self.message("Converted files", "That is inside the Skyrim Data folder; choose another folder.", self.Y)
            return
        self.conf["out"] = p
        save_conf(self.conf)

    def do_settings(self):
        while True:
            v = "on" if self.conf.get("extra_voices", True) else "off"
            p = "on" if self.conf.get("pvs", True) else "off"
            choice = self.choose("Settings", [
                (f"Language: {language(self.conf)[0] or 'not chosen'}   (texts, menus and signs; changing it converts nearly everything "
                 "again)", "lang"),
                (f"Extra voices: {v}   (~2.3 GB on the Vita: without them most people outside Riverwood and "
                 "Whiterun are silent)", "extra_voices"),
                (f"City visibility: {p}   (precomputed for the walled cities: faster there; about 1-2 hours more; "
                 "runs last and can be stopped)", "pvs"),
                ("Back", None)], "Changes apply to the next conversion. Turning something off later removes nothing "
                                 "from the Vita.")
            if choice == "lang":
                if not language(self.conf)[1]:
                    self.message("Language", "Choose the Skyrim Data folder first (menu 2).", self.Y)
                else:
                    self.ask_language(again=True)
            elif choice in ("extra_voices", "pvs"):
                self.conf[choice] = not self.conf.get(choice, True)
                save_conf(self.conf)
            else:
                return

    def do_convert(self):
        ok, msg = check_skyrim(self.conf["data"])
        if not ok:
            self.message("Convert", "Choose the Skyrim Data folder first (menu 2).\n\n" + msg, self.Y)
            return
        if not self.ask_language():
            return
        if not find_ffmpeg() and winget():
            if not self.confirm("ffmpeg", "ffmpeg is needed for Skyrim's music and voices. Install it now with winget "
                                "(Windows' package manager: winget install Gyan.FFmpeg, about 100 MB)?", default=True):
                return
            self.frame("Installing ffmpeg")
            self.put(4, 3, "winget install Gyan.FFmpeg … (this can take a few minutes)")
            self.scr.refresh()
            ok, text = install_ffmpeg_winget()
            if not ok:
                self.message("ffmpeg", "ffmpeg could not be installed:\n\n" + "\n".join(text.splitlines()[-12:]) +
                             "\n\nInstall it yourself (https://www.gyan.dev/ffmpeg/builds/) and press r.", self.Y)
                return
        if not find_ffmpeg():
            how = ("In Terminal: brew install ffmpeg\n(Homebrew: https://brew.sh)" if sys.platform == "darwin" else
                   "Windows: winget install Gyan.FFmpeg, or https://www.gyan.dev/ffmpeg/builds/" if WINDOWS else
                   "Install ffmpeg with your package manager")
            self.message("Convert", "ffmpeg is needed for Skyrim's music and voices.\n\n" + how, self.Y)
            return
        redo = ""
        files, problem = converted_state(self.conf)
        if files:
            c = self.choose("Convert", [("Check and finish (only redo what is missing)", ""),
                                        ("Convert everything again", "all"),
                                        ("Back", None)],
                            f"The converted files in {self.conf['out']} are complete.")
            if c is None:
                return
            redo = c
        elif problem.startswith(("outdated", "in ")):
            if not self.confirm("Convert", f"The converted files in {self.conf['out']} are {problem}.\n\nStart now?",
                                default=True):
                return
        elif not self.confirm("Convert", f"Convert Skyrim from\n  {self.conf['data']}\ninto\n  {self.conf['out']}\n\n"
                              "Everything the game needs takes about 10-15 minutes (Apple silicon) and uses all processor "
                              "cores. The optional last stage, city visibility, takes about 1-2 hours more; you can stop it "
                              "any time and copy (Settings turns it off).\n\nStart now?", default=True):
            return
        job = ConvertJob(self.conf, redo)
        while True:
            h, w = self.frame("Converting")
            done, total = job.progress()
            el = time.time() - job.t0
            self.bar(3, 3, w - 26, done / total)
            self.put(3, w - 21, f"{done}/{total}  {hms(el)}")
            rows = h - 14
            stages = job.stages
            cur = next((i for i, s in enumerate(stages) if s[2] in ("run", "fail")), len(stages) - 1)
            first = max(0, min(cur - rows // 2, len(stages) - rows))
            for i, (name, text, st) in enumerate(stages[first:first + rows]):
                mark, attr = {"done": (OK_MARK, self.G), "skip": (OK_MARK, self.G), "run": ("›", self.C | self.B),
                              "fail": (BAD_MARK, self.R), "wait": ("·", curses.A_DIM)}[st]
                extra = f"  {hms(time.time() - job.stage_t0)}" if st == "run" else (" (already done)" if st == "skip" else "")
                self.put(5 + i, 3, mark, attr)
                self.put(5 + i, 5, f"{text}{extra}", attr if st != "wait" else curses.A_DIM)
            y = 6 + rows
            self.put(y, 3, "log", curses.A_DIM)
            for i, line in enumerate(list(job.lines)[-(h - y - 3):]):
                self.put(y + 1 + i, 3, line, curses.A_DIM)
            if job.result:
                break
            if job.current == "pvs":
                self.put(4, 3, "The game's files are complete: you can stop now (q) and copy to the Vita. This optional "
                               "last stage can run another time.", self.G)
            self.footer("q = stop (continue later with Convert)")
            self.scr.refresh()
            self.scr.timeout(250)
            k = self.scr.getch()
            self.scr.timeout(-1)
            if k in (ord("q"), 27) and self.confirm("Stop", "Stop converting? Finished stages are kept.", default=False):
                job.cancel()
        try:
            job.proc.wait(timeout=10)
        except subprocess.TimeoutExpired:
            pass
        if job.result == "ok":
            files, _ = manifest_state(self.conf["out"])
            n = len(files or {})
            size = human(sum((files or {}).values()))
            self.message("Converted", f"Done in {hms(time.time() - job.t0)}: {n} files, {size} in {self.conf['out']}.\n\n"
                         "Next: connect the Vita (VitaShell, SELECT, ux0:) and choose Copy to the Vita.", self.G)
        elif job.result == "cancelled":
            files, _ = manifest_state(self.conf["out"])
            if files:
                self.message("Stopped", "Stopped during the optional last stage (city visibility). Everything the game "
                             "needs is converted: you can copy to the Vita now. Convert again later to add it.", self.G)
            else:
                self.message("Stopped", "Converting stopped. Choose Convert again to continue where it stopped.", self.Y)
        else:
            tail = "\n".join(list(job.lines)[-25:])
            self.message("Conversion failed", f"A stage failed. Its full log: {job.fail_log}\n\n{tail}", self.R)

    def pick_vita(self):
        vitas = find_vitas()
        if not vitas:
            self.message("Vita", "No Vita found.\n\nOn the Vita: open VitaShell, press SELECT and choose \"ux0:\". Then "
                         f"connect it to the {HOST} with the USB cable. It shows up in {FILE_MANAGER} like a memory "
                         "stick.\n\nIf another drive is the Vita, type its path in the next step.", self.Y)
            example = "E:" if WINDOWS else "/Volumes/PS Vita"
            p = self.ask("Vita", f"Path of the Vita's mounted ux0 (for example {example}), or Esc:")
            if not p:
                return None
            p = clean_path(p)
            if not os.path.isdir(os.path.join(p, "data")):
                self.message("Vita", f"{p} has no data/ folder: that is not a Vita's ux0.", self.Y)
                return None
            vitas = [p]
        if len(vitas) > 1:
            v = self.choose("Which Vita?", [(x, x) for x in vitas])
            if not v:
                return None
        else:
            v = vitas[0]
        self.conf["vita"] = v
        save_conf(self.conf)
        return v

    def run_transfer(self, title, job, show_state=True):
        while True:
            h, w = self.frame(title)
            el = time.time() - job.t0
            frac = job.done_bytes / job.total_bytes if job.total_bytes else 0.0
            state = getattr(job, "state", "")
            self.put(4, 3, (state.capitalize() + ": " if show_state and state else "") + job.current)
            self.bar(6, 3, w - 8, frac)
            speed = job.done_bytes / el if el > 1 else 0
            eta = (job.total_bytes - job.done_bytes) / speed if speed > 0 else 0
            self.put(7, 3, f"{human(job.done_bytes)} of {human(job.total_bytes)}   {human(speed)}/s   "
                           f"{'left ' + hms(eta) if eta else ''}")
            for i, line in enumerate(list(job.log)[-(h - 12):]):
                self.put(9 + i, 3, line, self.R if line.startswith(("BAD", "error")) else 0)
            if job.result:
                return
            self.footer("q = stop")
            self.scr.refresh()
            self.scr.timeout(250)
            k = self.scr.getch()
            self.scr.timeout(-1)
            if k in (ord("q"), 27):
                job.cancelled = True

    def do_copy(self):
        files, problem = converted_state(self.conf)
        if not files:
            self.message("Copy", f"Convert the game first (menu 4): {problem}.", self.Y)
            return
        if not find_vpk():
            self.message("Copy", "OpenSKVita.vpk is missing next to this installer.", self.Y)
            return
        v = self.pick_vita()
        if not v:
            return
        dest, name, how = vita_target(v)
        need = sum(files.values())
        installed = os.path.isdir(os.path.join(v, "app", TITLE_ID))
        text = (f"Vita: {v}\nData folder on the Vita: {name}" + (" (from data_root.txt)" if how != "default" else "") +
                f"\nConverted files: {len(files)}, {human(need)} (files already on the Vita are skipped)\n"
                f"Free on the Vita: {human(shutil.disk_usage(v).free)}\n\n"
                "The VPK goes to ux0:OpenSKVita.vpk. Every copied file is read back from the card to check it.")
        if not self.confirm("Copy to the Vita", text + "\n\nStart copying?", default=True):
            return
        update = False
        if installed:
            update = self.confirm("Installed game", "OpenSK Vita is already installed on this Vita. Replace the program as well, so "
                                  "the new version runs without installing the VPK again?\n\n" + LIVEAREA_NOTE, default=True)
        job = CopyJob(self.conf, v, files, update)
        self.run_transfer("Copying to the Vita", job)
        if job.result == "ok":
            steps = ("In VitaShell press CIRCLE to leave USB mode.\n" +
                     ("The installed game was updated: start OpenSK Vita from the LiveArea.\n" + LIVEAREA_NOTE + "\n" if update else
                      "Open ux0: in VitaShell, select OpenSKVita.vpk, press CROSS and install it. Then start OpenSK Vita "
                      "from the LiveArea.\n") +
                     "Close VitaShell first (hold PS, close it): a suspended app slows the game down.")
            self.message("Copied", f"Everything was copied and checked.\n\n{steps}", self.G)
        elif job.result == "cancelled":
            self.message("Stopped", "Copying stopped. Copy again to continue; finished files are skipped.", self.Y)
        else:
            self.message("Copy failed", job.error + "\n\n" + "\n".join(list(job.log)[-15:]), self.R)

    def do_verify(self):
        files, problem = converted_state(self.conf)
        if not files:
            self.message("Check", f"Nothing to compare with: {problem}.", self.Y)
            return
        v = self.pick_vita()
        if not v:
            return
        dest, name, _ = vita_target(v)
        missing = [n for n in files if not os.path.isfile(os.path.join(dest, n))]
        if missing:
            self.message("Check", f"{len(missing)} of {len(files)} files are not in {name} on the Vita "
                         f"(for example {missing[0]}). Copy to the Vita first (menu 5).", self.Y)
            return
        if not self.confirm("Check the copy", f"Read all {len(files)} files ({human(sum(files.values()))}) back from "
                            f"{name} on the Vita and compare them with this {HOST}'s? Over USB this takes several "
                            "minutes.",
                            default=True):
            return
        job = VerifyJob(self.conf, v, files)
        self.run_transfer("Checking the copy on the Vita", job, show_state=False)
        if job.result == "ok":
            vpk_ok = os.path.isdir(os.path.join(v, "app", TITLE_ID))
            self.message("Check", f"All {len(files)} files on the Vita are correct." +
                         ("" if vpk_ok else "\n\nThe game itself is not installed yet: install ux0:OpenSKVita.vpk "
                          "with VitaShell."), self.G)
        elif job.result == "fail":
            self.message("Check", f"{len(job.bad)} file(s) differ: " + ", ".join(job.bad[:8]) +
                         "\n\nCopy to the Vita again: it replaces exactly the files that differ.", self.R)

    def do_clean(self):
        v = self.pick_vita()
        if not v:
            return
        left = vita_leftovers(v, manifest_state(self.conf["out"])[0])
        if not left:
            self.message("Test files", "No test, benchmark or old files on the Vita. Saves are never touched.", self.G)
            return
        names = "\n".join("  " + n for _, n in left[:40]) + (f"\n  … and {len(left) - 40} more" if len(left) > 40 else "")
        if self.confirm("Remove test and old files", "These files switch the game into test, benchmark or developer modes, "
                        f"are results of such runs, or are game data an older conversion made that the game would still "
                        f"load:\n\n{names}\n\nSaves (ux0:data/opensk/saves/), the log and the game "
                        "data stay. Remove them?", default=False):
            n = 0
            for p, _ in left:
                try:
                    os.remove(p)
                    n += 1
                except OSError:
                    pass
            self.message("Test files", f"Removed {n} file(s).", self.G)


# ------------------------------------------------------------------------------------------------------------ plain commands
def print_status(conf):
    for label, ok, text in status(conf):
        print(f"{'ok ' if ok else 'NO '} {label:<12} {text}")


def cli_convert(conf, args):
    ok, msg = check_skyrim(conf["data"])
    if not ok:
        sys.exit(f"Skyrim Data folder: {msg} (use --data)")
    lang, found = language(conf)
    if len(found) > 1 and not lang:
        sys.exit(f"this copy of Skyrim has {', '.join(found)}: choose with --lang")
    cmd = convert_cmd("--data", conf["data"], "--out", conf["out"])
    cmd += convert_options(conf)
    if args.redo:
        cmd += ["--redo", args.redo]
    sys.exit(subprocess.call(cmd, env=child_env()))


def cli_vita(conf, args):
    if args.vita:
        return clean_path(args.vita)
    v = find_vitas()
    if not v:
        sys.exit("no Vita found: VitaShell, SELECT, ux0:, USB cable (or --vita " +
                 ("E:)" if WINDOWS else "/Volumes/NAME)"))
    return v[0]


def cli_wait(job, label):
    last = 0
    while job.result is None:
        time.sleep(0.5)
        while job.log and last < len(job.log):
            last += 1
        if job.total_bytes:
            sys.stdout.write(f"\r{label}: {human(job.done_bytes)} / {human(job.total_bytes)}  {job.current[:40]:<40}")
            sys.stdout.flush()
    print()
    for line in job.log:
        print(line)


def cli_copy(conf, args):
    files, problem = converted_state(conf)
    if not files:
        sys.exit(f"convert first: {problem}")
    v = cli_vita(conf, args)
    print(f"Vita {v}, data -> {vita_target(v)[1]}")
    if not args.yes and input("copy now? [Y/n] ").strip().lower() not in ("", "y", "yes"):
        return
    job = CopyJob(conf, v, files, update_eboot=args.update_eboot)
    cli_wait(job, "copy")
    if job.result == "ok" and args.update_eboot:
        print(LIVEAREA_NOTE)
    sys.exit(0 if job.result == "ok" else 1)


def cli_verify(conf, args):
    files, problem = converted_state(conf)
    if not files:
        sys.exit(f"nothing to compare with: {problem}")
    job = VerifyJob(conf, cli_vita(conf, args), files)
    cli_wait(job, "verify")
    sys.exit(0 if job.result == "ok" else 1)


def cli_clean(conf, args):
    left = vita_leftovers(cli_vita(conf, args), manifest_state(conf["out"])[0])
    if not left:
        print("no test files")
        return
    for _, n in left:
        print("  " + n)
    if args.yes or input("remove these? [y/N] ").strip().lower() in ("y", "yes"):
        for p, _ in left:
            os.remove(p)
        print(f"removed {len(left)}")


def main():
    ap = argparse.ArgumentParser(description="OpenSK-Vita installer", formatter_class=argparse.RawDescriptionHelpFormatter,
                                 epilog=__doc__)
    ap.add_argument("command", nargs="?", default="menu", choices=["menu", "status", "convert", "copy", "verify", "clean"])
    ap.add_argument("--data")
    ap.add_argument("--lang", help="the language to convert, when this copy of Skyrim has several (kept for the next time)")
    ap.add_argument("--out")
    ap.add_argument("--vita")
    ap.add_argument("--no-extra-voices", action="store_true")
    ap.add_argument("--no-pvs", action="store_true", help="convert: skip the city visibility tables (saves about 1-2 hours)")
    ap.add_argument("--redo", default="", help="convert: stages to run again (all = everything)")
    ap.add_argument("--update-eboot", action="store_true", help="copy: also replace the installed game's program")
    ap.add_argument("--yes", action="store_true")
    args = ap.parse_args()
    conf = load_conf()
    if args.data:
        conf["data"] = clean_path(args.data)
    if args.out:
        conf["out"] = clean_path(args.out)
    if not conf["data"]:
        c = skyrim_candidates()
        conf["data"] = c[0] if c else ""
    if args.lang:
        found = convert_all.found_languages(conf["data"]) if conf["data"] else []
        conf["lang"] = next((x for x in found if x.lower() == args.lang.lower()), args.lang)
        if found and conf["lang"] not in found:
            sys.exit(f"this copy of Skyrim has no {args.lang} texts, only {', '.join(found)}")
    if args.no_extra_voices:
        conf["extra_voices"] = False
    if args.no_pvs:
        conf["pvs"] = False
    if args.data or args.lang or args.out or args.no_extra_voices or args.no_pvs:
        save_conf(conf)
    # a downloaded release: macOS quarantines its programs; the converters must be allowed to run
    if sys.platform == "darwin" and os.path.isdir(os.path.join(ROOT, "bin")):
        subprocess.run(["xattr", "-dr", "com.apple.quarantine", ROOT], stderr=subprocess.DEVNULL, check=False)
    if args.command == "menu":
        if curses is None:
            print_status(conf)
            print("\n(the menu needs the curses module: on Windows pip install windows-curses; or use: "
                  "status | convert | copy | verify | clean)")
            return
        if not sys.stdin.isatty() or not sys.stdout.isatty():
            print_status(conf)
            print("\n(run in a terminal for the menu, or use: status | convert | copy | verify | clean)")
            return
        os.environ.setdefault("ESCDELAY", "25")
        curses.wrapper(lambda scr: UI(scr, conf).main())
        return
    {"status": lambda c, a: print_status(c), "convert": cli_convert, "copy": cli_copy, "verify": cli_verify,
     "clean": cli_clean}[args.command](conf, args)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        print()
