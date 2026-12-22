#!/usr/bin/env python3
"""Drives OpenSK on a real PS Vita over the USB cable: opens and closes the game, moves files, runs unattended tests.

  vita_usb.py install [/Volumes/NAME]    once: puts the link's two modules on the card (Vita in USB drive mode). Open the
                                         game once by hand afterwards; that starts the link until the Vita restarts.
  vita_usb.py uninstall [/Volumes/NAME]  takes them off again (or over the cable when no volume is given)
  vita_usb.py status                     is the Vita there, is the game running
  vita_usb.py launch | quit | off        opens the game / closes it / stops the link
  vita_usb.py awake HOURS                no automatic standby for that long (0: as usual again). Runs keep to it: they
                                         no longer hand the Vita back to standby at their end while it lasts. The end
                                         time is kept in ~/.opensk/vita_awake_until; after a Vita restart, run it again.
  vita_usb.py ls PATH | get PATH FILE | put FILE PATH | rm PATH     files on the Vita (ux0:data/opensk..., ux0:app/OSKV00001/)
  vita_usb.py run [options]              an unattended test run:
      --eboot             load this checkout's build first (build/vita; must be a clean commit, --allow-dirty overrides)
      --routes DIR        benchmark routes (bench/routes, bench/routes_full ...); --matrix: the GPU matrix
      --file NAME=TEXT    a trigger file in ux0:data/opensk for this run only (repeatable)
      --upload FILE       FILE into ux0:data/opensk under its own name; it stays there (repeatable)
      --timeout MIN (30)  --tag NAME  --sound  --out DIR

Only one vita_usb.py uses the Vita at a time (any checkout): the others wait on ~/.opensk/vita.lock.
The other end is tools/usblink (docs/VITA_AUTOMATION.md). Nothing touches the memory card while the game runs: the Vita is
only asked whether the game is still open. Results go to bench/hardware (label HARDWARE), pictures to ~/OpenSK-Vita-shots.
"""
import argparse, glob, os, re, select, shutil, subprocess, sys, termios, time, tty, zlib
from datetime import datetime

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
GAME = "OSKV00001"
DATA = "ux0:data/opensk"
BLOCK = 0x8000
SONY = 0x054C
RESULTS = re.compile(r"^(bench_.*\.(csv|json)|gpu_matrix\.csv|gpu_matrix_meta\.json|run_done\.txt|heartbeat\.txt|log\.txt|"
                     r"(rm_)?shot_\d+\.bmp|seq_\d+\.raw)$")


class LinkError(Exception):
    pass


def log(msg):
    print(f"[vita_usb {datetime.now():%H:%M:%S}] {msg}", flush=True)


class Tty:
    """The Vita as a serial port (the system's own driver)."""

    def __init__(self, path):
        self.fd = os.open(path, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        self.name = path
        tty.setraw(self.fd)
        a = termios.tcgetattr(self.fd)
        a[2] |= termios.CLOCAL | termios.CREAD
        termios.tcsetattr(self.fd, termios.TCSANOW, a)
        termios.tcflush(self.fd, termios.TCIOFLUSH)

    def read(self, n, timeout):
        if not select.select([self.fd], [], [], timeout)[0]:
            return b""
        try:
            d = os.read(self.fd, n)
        except OSError as e:
            raise LinkError(f"the Vita went away ({e})")
        if not d:
            raise LinkError("the Vita went away")
        return d

    def write(self, data):
        v = memoryview(data)
        end = time.monotonic() + 20
        while v:
            if not select.select([], [self.fd], [], 1)[1]:
                if time.monotonic() > end:
                    raise LinkError("the Vita does not take any data")
                continue
            try:
                v = v[os.write(self.fd, v):]
            except BlockingIOError:
                continue
            except OSError as e:
                raise LinkError(f"the Vita went away ({e})")

    def close(self):
        os.close(self.fd)


class Bulk:
    """The same without a system driver: the bulk endpoints through libusb."""

    def __init__(self, dev):
        import usb.util as uu
        self.dev, self.buf, self.name = dev, b"", f"USB {dev.idVendor:04x}:{dev.idProduct:04x}"
        cfg = dev.get_active_configuration()
        self.ep_in = self.ep_out = None
        for intf in cfg:
            eps = [e for e in intf if uu.endpoint_type(e.bmAttributes) == uu.ENDPOINT_TYPE_BULK]
            i = [e for e in eps if uu.endpoint_direction(e.bEndpointAddress) == uu.ENDPOINT_IN]
            o = [e for e in eps if uu.endpoint_direction(e.bEndpointAddress) == uu.ENDPOINT_OUT]
            if i and o:
                uu.claim_interface(dev, intf.bInterfaceNumber)
                self.ep_in, self.ep_out = i[0], o[0]
                try:
                    dev.ctrl_transfer(0x21, 0x22, 3, intf.bInterfaceNumber)  # "the port is open" (DTR + RTS)
                except Exception:
                    pass
        if not self.ep_in:
            raise LinkError("no data endpoints")

    def read(self, n, timeout):
        import usb.core
        if not self.buf:
            try:
                self.buf = bytes(self.ep_in.read(65536, int(timeout * 1000) or 1))
            except usb.core.USBTimeoutError:
                return b""
            except usb.core.USBError as e:
                raise LinkError(f"the Vita went away ({e})")
        d, self.buf = self.buf[:n], self.buf[n:]
        return d

    def write(self, data):
        import usb.core
        try:
            self.ep_out.write(data, 20000)
        except usb.core.USBError as e:
            raise LinkError(f"the Vita went away ({e})")

    def close(self):
        import usb.util
        usb.util.dispose_resources(self.dev)


class Vita:
    def __init__(self, port):
        self.p = port
        self.buf = b""

    # ---- lines and bytes
    def line(self, timeout=10):
        end = time.monotonic() + timeout
        while b"\n" not in self.buf:
            left = end - time.monotonic()
            if left <= 0:
                raise LinkError("the Vita does not answer")
            self.buf += self.p.read(65536, min(left, 1))
        l, self.buf = self.buf.split(b"\n", 1)
        return l.decode(errors="replace").strip("\r")

    def bytes(self, n, timeout=30):
        end = time.monotonic() + timeout
        while len(self.buf) < n:
            if time.monotonic() > end:
                raise LinkError("the Vita stopped sending")
            self.buf += self.p.read(65536, 1)
        d, self.buf = self.buf[:n], self.buf[n:]
        return d

    def write_cmd(self, cmd):
        raw = cmd.encode() + b"\n"
        if len(raw) % 64 == 0:
            raw = cmd.encode() + b"\r\n"  # avoid exact USB bulk packet size (missing ZLP hangs Vita recv)
        self.p.write(raw)

    def ask(self, cmd, timeout=10):
        self.write_cmd(cmd)
        return self.line(timeout)

    def ok(self, cmd, timeout=10):
        r = self.ask(cmd, timeout)
        if not r.startswith("ok"):
            raise LinkError(f"{cmd.split(' ')[0]}: {r}")
        return r[3:]

    # ---- what the Vita does
    def hello(self):
        self.p.write(b"\nhello\n")
        end = time.monotonic() + 3
        while time.monotonic() < end:
            try:
                if self.line(1).startswith("osk-link 1"):
                    return True
            except LinkError:
                self.p.write(b"\nhello\n")
        return False

    def running(self):
        return self.ok(f"running {GAME}") == "1"

    def awake(self, seconds):
        self.ok(f"awake {int(seconds)}")

    def launch(self):
        for _ in range(4):  # one that comes right after the last game closed is ignored
            self.ok(f"launch {GAME}", 20)
            for _ in range(10):
                time.sleep(1)
                if self.running():
                    return
        raise LinkError("the game did not open")

    def quit(self):
        if not self.running():
            return
        self.ok(f"quit {GAME}", 20)
        for _ in range(20):
            time.sleep(0.5)
            if not self.running():
                time.sleep(2)
                return
        raise LinkError("the game does not close")

    def ls(self, path):
        self.write_cmd(f"ls {path}")
        out = {}
        while True:
            l = self.line(20)
            if l.startswith("ok"):
                return out
            if l.startswith("err"):
                raise LinkError(f"ls {path}: {l}")
            kind, size, name = l.split(" ", 2)
            out[name] = int(size) if kind == "f" else -1

    def get(self, path, dst):
        size = int(self.ok(f"get {path}")) & 0xFFFFFFFF
        crc, left = 0, size
        with open(dst, "wb") as f:
            while left:
                self.p.write(b"+")
                d = self.bytes(min(left, BLOCK))
                crc = zlib.crc32(d, crc)
                f.write(d)
                left -= len(d)
        r = self.line(20)
        if r != f"ok {crc:08X}":
            raise LinkError(f"{path} did not arrive intact ({r}, here {crc:08X})")
        return size

    def put(self, src, path):
        data_len = os.path.getsize(src)
        if data_len >= 1 << 31:
            raise LinkError(f"{src}: too big")
        self.ok(f"put {data_len} {path}", 20)
        crc, t0 = 0, time.monotonic()
        with open(src, "rb") as f:
            while True:
                d = f.read(BLOCK)
                if not d:
                    break
                crc = zlib.crc32(d, crc)
                self.p.write(d)
                r = self.line(60)
                if r != "+":
                    raise LinkError(f"{path}: {r}")
        r = self.line(60)
        if r != f"ok {crc:08X}":
            raise LinkError(f"{path} did not arrive intact ({r}, here {crc:08X})")
        return data_len / max(time.monotonic() - t0, 1e-3)

    def put_text(self, text, path):
        tmp = os.path.join(ROOT, "build", "vita_usb.tmp")
        os.makedirs(os.path.dirname(tmp), exist_ok=True)
        with open(tmp, "w") as f:
            f.write(text)
        self.put(tmp, path)

    def rm(self, path):
        return self.ask(f"rm {path}").startswith("ok")


def ports():
    only = os.environ.get("VITA_USB_PORT")
    for path in [only] if only else sorted(glob.glob("/dev/cu.usbmodem*")):
        try:
            yield Tty(path)
        except (OSError, termios.error):
            pass
    if only:
        return
    try:
        import usb.core
        for dev in usb.core.find(find_all=True, idVendor=SONY) or []:
            if dev.idProduct == 0x04E4:  # content manager mode
                continue
            try:
                yield Bulk(dev)
            except Exception:
                pass
    except Exception:
        pass


def connect(wait=0):
    end = time.monotonic() + wait
    while True:
        for p in ports():
            v = Vita(p)
            try:
                if v.hello():
                    return v
            except LinkError:
                pass
            p.close()
        if time.monotonic() >= end:
            break
        time.sleep(2)
    raise SystemExit("No Vita on the link. It needs: the cable in, the Vita awake, and the game opened once since the Vita "
                     "started (after `vita_usb.py install`).")


def volume(arg):
    if arg:
        return arg
    for v in sorted(glob.glob("/Volumes/*")):
        if os.path.isdir(f"{v}/data/opensk") and os.path.isdir(f"{v}/app"):
            return v
    return None


def install(arg, remove=False):
    vol = volume(arg)
    if remove and not vol:
        v = connect()
        for n in ("on.txt", "tried.txt", "osk_link.suprx", "osk_link_k.skprx"):
            v.rm(f"{DATA}/link/{n}")
        v.ok("off")
        return log("taken off the Vita")
    if not vol:
        raise SystemExit("The Vita's card is not here: put the Vita in USB drive mode first.")
    d = f"{vol}/data/opensk/link"
    if remove:
        for n in ("on.txt", "tried.txt", "osk_link.suprx", "osk_link_k.skprx"):
            if os.path.exists(f"{d}/{n}"):
                os.remove(f"{d}/{n}")
        return log(f"taken off {vol}")
    os.makedirs(d, exist_ok=True)
    for n in ("osk_link.suprx", "osk_link_k.skprx"):
        shutil.copyfile(f"{ROOT}/build/vita/tools/usblink/{n}", f"{d}/{n}")
        if open(f"{d}/{n}", "rb").read() != open(f"{ROOT}/build/vita/tools/usblink/{n}", "rb").read():
            raise SystemExit(f"{n} did not copy intact")
    with open(f"{d}/on.txt", "w") as f:
        f.write("1\n")
    log(f"on {vol}. Eject it, leave USB drive mode, and open the game once with the cable in.")


def build_id():
    with open(f"{ROOT}/build/vita/generated/osk_build_id.h") as f:
        return re.search(r'OSK_BUILD_ID "(.*)"', f.read()).group(1)


AWAKE_FILE = os.path.expanduser("~/.opensk/vita_awake_until")  # shared by every checkout / worktree


def awake_left():
    """Seconds of the standing `awake HOURS` request still to go (0: none)."""
    try:
        return max(0, int(float(open(AWAKE_FILE).read().strip()) - time.time()))
    except (OSError, ValueError):
        return 0


def stay_awake(v, seconds):
    """awake for at least `seconds`, never less than the standing request"""
    v.awake(max(int(seconds), awake_left()))


def run(a):
    extra = dict(kv.split("=", 1) for kv in a.file)
    triggers = {"autoexit.txt": "1"}
    if not a.sound:
        triggers["mute.txt"] = "1"
    if a.routes:
        d = a.routes if os.path.isabs(a.routes) else f"{ROOT}/{a.routes}"
        triggers["route.txt"] = "".join(open(f).read() for f in sorted(glob.glob(f"{d}/*.route")))
    if a.matrix:
        triggers["gpu_matrix.txt"] = " "
    triggers.update(extra)
    # autocombat.txt (with automagic.txt: the spell captures) never ends by itself: the run closes the game at --timeout
    ending = {"route.txt", "gpu_matrix.txt", "intro.txt", "autoracemenu.txt", "capture.txt", "menus_demo.txt", "menu_script.txt",
              "autocombat.txt", "loadsave.txt"}
    if not ending & set(triggers):
        raise SystemExit("nothing to run: --routes, --matrix or a --file that runs something (" + ", ".join(sorted(ending)) + ")")

    bid = build_id()
    if a.eboot and bid.endswith("+") and not a.allow_dirty:
        raise SystemExit(f"build {bid} has uncommitted changes (--allow-dirty)")
    v = connect(a.wait)
    log(f"Vita on {v.p.name}, build {bid}")
    stay_awake(v, 600)
    v.quit()
    if a.eboot:
        dep = f"{ROOT}/build/vita_deployed/{bid}"
        os.makedirs(dep, exist_ok=True)
        for n in ("osk", "eboot.bin"):
            shutil.copyfile(f"{ROOT}/build/vita/engine/app/{n}", f"{dep}/{n}")
        rate = v.put(f"{dep}/eboot.bin", f"ux0:app/{GAME}/eboot.bin")
        log(f"build loaded ({rate / 1048576:.1f} MB/s)")
    for f in a.upload:
        stay_awake(v, 3600)
        rate = v.put(f, f"{DATA}/{os.path.basename(f)}")
        log(f"{os.path.basename(f)} ({os.path.getsize(f) / 1048576:.1f} MB, {rate / 1048576:.1f} MB/s)")

    # results of an earlier run make room; the log of the user's own play is kept on this side
    old = [n for n in v.ls(DATA) if RESULTS.match(n)]
    if old:
        keep = f"{ROOT}/build/vita_usb_old/{datetime.now():%Y%m%d_%H%M%S}"
        os.makedirs(keep, exist_ok=True)
        for n in old:
            v.get(f"{DATA}/{n}", f"{keep}/{n}")
            v.rm(f"{DATA}/{n}")
        log(f"{len(old)} older result files moved to {keep}")
    dumps = {n for n in v.ls("ux0:data") if n.startswith("psp2core-")}

    status, t0 = "done", time.monotonic()
    try:
        for n, text in triggers.items():
            v.put_text(text, f"{DATA}/{n}")
        log("opening the game: " + ", ".join(sorted(triggers)))
        stay_awake(v, a.timeout * 60 + 120)
        v.launch()
        t0 = time.monotonic()
        while True:
            time.sleep(5)
            if not v.running():
                break
            if time.monotonic() - t0 > a.timeout * 60:
                status = "timeout"
                log("out of time: closing the game")
                v.quit()
                break
        log(f"the game closed after {(time.monotonic() - t0) / 60:.1f} min")
        time.sleep(3)
    finally:
        try:
            if not v.running():
                for n in triggers:
                    v.rm(f"{DATA}/{n}")
        except LinkError as e:
            log(f"WARNING: test settings left on the Vita ({e}): {', '.join(triggers)}")

    files = [n for n in v.ls(DATA) if RESULTS.match(n)]
    new = [n for n in v.ls("ux0:data") if n.startswith("psp2core-") and n not in dumps]
    if new:
        status = "crash"
    elif status == "done":
        status = "done" if "run_done.txt" in files else "ended_early"
    name = f"engine_{datetime.now():%Y%m%d_%H%M}_{bid}" + (f"_{a.tag}" if a.tag else "") + ("" if status == "done" else f"_{status}")
    out = os.path.join(a.out or f"{ROOT}/bench/hardware", name)
    shots = os.path.expanduser(f"~/OpenSK-Vita-shots/{name}")
    os.makedirs(out, exist_ok=True)
    for n in files:
        d = out
        if n.endswith((".bmp", ".raw")):  # pictures show game assets: never inside the repository
            d = shots
            os.makedirs(d, exist_ok=True)
        v.get(f"{DATA}/{n}", f"{d}/{n}")
        v.rm(f"{DATA}/{n}")
    for n in new:
        v.get(f"ux0:data/{n}", f"{out}/{n}")
        with open(f"{out}/crash.txt", "w") as f:
            subprocess.run([sys.executable, f"{ROOT}/scripts/vita_core.py", "--all", f"{out}/{n}",
                            f"{ROOT}/build/vita/engine/app/osk"], stdout=f, stderr=subprocess.STDOUT)
    stay_awake(v, 0)
    if glob.glob(f"{out}/bench_*_summary.json"):
        subprocess.run([f"{ROOT}/scripts/bench_slice.sh", "import", out, "--out", f"{out}/summary"], stdout=subprocess.DEVNULL)
    if os.path.exists(f"{out}/gpu_matrix.csv"):
        subprocess.run([sys.executable, f"{ROOT}/scripts/gpu_matrix_report.py", out, "-o", f"{out}/gpu_matrix_report.md"],
                       stdout=subprocess.DEVNULL)
    log(f"{status}: {out} (HARDWARE)" + (f", pictures {shots}" if os.path.isdir(shots) else ""))
    return 0 if status == "done" else 1


LOCK_FILE = os.path.expanduser("~/.opensk/vita.lock")  # one user of the Vita at a time, across every checkout / worktree


def take_vita(what):
    """Waits until no other vita_usb.py (any checkout) is using the Vita, then holds it until this process ends."""
    import fcntl
    os.makedirs(os.path.dirname(LOCK_FILE), exist_ok=True)
    f = open(LOCK_FILE, "a+")
    try:
        fcntl.flock(f, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except BlockingIOError:
        f.seek(0)
        log(f"the Vita is busy ({f.read().strip() or 'another run'}): waiting")
        fcntl.flock(f, fcntl.LOCK_EX)
    f.seek(0)
    f.truncate()
    f.write(f"pid {os.getpid()} {what} from {ROOT} since {datetime.now():%H:%M:%S}\n")
    f.flush()
    return f  # kept open: the lock lasts as long as the process


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sp = ap.add_subparsers(dest="cmd", required=True)
    for c in ("install", "uninstall"):
        sp.add_parser(c).add_argument("volume", nargs="?")
    for c in ("status", "launch", "quit", "off"):
        sp.add_parser(c)
    sp.add_parser("awake").add_argument("hours", type=float)
    for c, args in (("ls", ["path"]), ("get", ["path", "file"]), ("put", ["file", "path"]), ("rm", ["path"])):
        p = sp.add_parser(c)
        for x in args:
            p.add_argument(x)
    r = sp.add_parser("run")
    r.add_argument("--eboot", action="store_true")
    r.add_argument("--allow-dirty", action="store_true")
    r.add_argument("--routes")
    r.add_argument("--matrix", action="store_true")
    r.add_argument("--file", action="append", default=[])
    r.add_argument("--upload", action="append", default=[])
    r.add_argument("--timeout", type=float, default=30)
    r.add_argument("--wait", type=float, default=0)
    r.add_argument("--tag")
    r.add_argument("--out")
    r.add_argument("--sound", action="store_true")
    a = ap.parse_args()
    lock = take_vita(a.cmd + (f" {a.tag}" if getattr(a, "tag", None) else ""))  # noqa: F841 (held until exit)
    if a.cmd in ("install", "uninstall"):
        return install(a.volume, a.cmd == "uninstall")
    if a.cmd == "run":
        return run(a)
    v = connect()
    if a.cmd == "status":
        print(f"Vita on {v.p.name}: the game is {'open' if v.running() else 'closed'}")
    elif a.cmd == "launch":
        v.launch()
    elif a.cmd == "quit":
        v.quit()
    elif a.cmd == "off":
        v.ok("off")
    elif a.cmd == "awake":
        secs = max(0, int(a.hours * 3600))
        os.makedirs(os.path.dirname(AWAKE_FILE), exist_ok=True)
        with open(AWAKE_FILE, "w") as f:
            f.write(f"{time.time() + secs:.0f}\n")
        v.awake(secs)
        print(f"no automatic standby for {a.hours:g} h" if secs else "standby as usual")
    elif a.cmd == "ls":
        for n, s in sorted(v.ls(a.path).items()):
            print(f"{'dir' if s < 0 else s:>12} {n}")
    elif a.cmd == "get":
        print(v.get(a.path, a.file), "bytes")
    elif a.cmd == "put":
        print(f"{v.put(a.file, a.path) / 1048576:.1f} MB/s")
    elif a.cmd == "rm":
        print("ok" if v.rm(a.path) else "not removed")


if __name__ == "__main__":
    try:
        sys.exit(main())
    except LinkError as e:
        sys.exit(f"vita_usb: {e}")
