#!/usr/bin/env bash
# Builds a user release: the VPK, the converters, the installer and its guide, for macOS (Apple silicon + Intel, macOS 12
# or newer) as dist/OpenSK-Vita-VERSION-macos.zip and for Windows (10 and 11, x64) as dist/OpenSK-Vita-VERSION-windows.zip
# (+ the VPK on its own and SHA256SUMS). Runs on a Mac; the Windows converters are cross-compiled with MinGW-w64
# (brew install mingw-w64) and the Windows zip carries its own Python (python.org's embeddable build + windows-curses).
#
#   scripts/make_release.sh [--version 0.1.0] [--allow-dirty] [--test] [--no-windows] [--out DIR]
#
#   --version V     release version (default: the latest git tag vX.Y.Z, else 0.1.0); the VPK's app version is
#                   MAJOR.MINOR as NN.NN (param.sfo APP_VER)
#   --allow-dirty   build from uncommitted changes (the build id then ends in "+"); refused otherwise, so every
#                   release maps to one commit
#   --test          also build and run the host tests (ctest --preset host) first
#   --no-windows    only the macOS zip
#   --out DIR       default dist/
#
# Contains no game data: users convert their own copy of Skyrim with the installer (scripts/opensk_install.py).
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
VERSION="" DIRTY=0 TEST=0 WINDOWS=1 DIST="$ROOT/dist"
while [ $# -gt 0 ]; do
  case "$1" in
    --version) VERSION="$2"; shift ;;
    --allow-dirty) DIRTY=1 ;;
    --test) TEST=1 ;;
    --no-windows) WINDOWS=0 ;;
    --out) DIST="$2"; shift ;;
    -h|--help) awk 'NR > 1 && /^#/ { sub(/^# ?/, ""); print; next } NR > 1 { exit }' "$0"; exit 0 ;;
    *) echo "make_release: unknown option $1" >&2; exit 2 ;;
  esac
  shift
done
die() { echo "make_release: $*" >&2; exit 1; }
[ "$(uname)" = Darwin ] || die "builds the macOS release: run it on a Mac"
if [ "$WINDOWS" = 1 ] && ! command -v x86_64-w64-mingw32-g++ >/dev/null; then
  die "the Windows converters need MinGW-w64: brew install mingw-w64 (or pass --no-windows)"
fi
# The Windows zip's own Python and its curses module (the installer's menu), pinned by hash.
PY_WIN_VER=3.14.10
PY_WIN_SHA256=90905e64a840557d8c1bc4f5b74db3d7ee85e3ffb217611cac1c7813acea4159
PY_WIN_URL="https://www.python.org/ftp/python/$PY_WIN_VER/python-$PY_WIN_VER-embed-amd64.zip"
CURSES_WHL=windows_curses-2.4.2-cp314-cp314-win_amd64.whl
CURSES_SHA256=6c22cb0310500dfbfe54c76354e37070e300d5473596d48ac4f9c65b2d578b6f
CURSES_URL="https://files.pythonhosted.org/packages/6f/6a/1f8754de746474a049a841e139b443b250a96908d6913ccf2db9a4303584/$CURSES_WHL"
if [ -z "$VERSION" ]; then
  VERSION=$(git describe --tags --abbrev=0 --match 'v[0-9]*' 2>/dev/null | sed 's/^v//' || true)
  VERSION=${VERSION:-0.1.0}
fi
echo "$VERSION" | grep -Eq '^[0-9]+\.[0-9]+(\.[0-9]+)?([-+][0-9A-Za-z.]+)?$' || die "version must look like 0.1.0"
MAJOR=${VERSION%%.*}; REST=${VERSION#*.}; MINOR=${REST%%[.+-]*}
APP_VER=$(printf '%02d.%02d' "$MAJOR" "$MINOR")
if [ "$DIRTY" = 0 ] && ! git diff --quiet HEAD -- 2>/dev/null; then
  die "uncommitted changes in tracked files: commit them, or pass --allow-dirty"
fi
# The LiveArea's picture has the version painted on it (1.4.0 went out with the picture of 1.3.0). The file beside it says which.
PICTURE=$(cat engine/app/sce_sys/livearea/VERSION)
[ "$PICTURE" = "${VERSION%%[-+]*}" ] || die "engine/app/sce_sys/livearea/contents/bg0.png says $PICTURE: make the picture for $VERSION and write that into livearea/VERSION"
SHA=$(git rev-parse --short HEAD)
git diff --quiet HEAD -- 2>/dev/null || SHA="$SHA+"
NAME="OpenSK-Vita-$VERSION"
STAGE="$DIST/$NAME"
T0=$(date +%s)
step() { echo "== [$(( $(date +%s) - T0 ))s] $*"; }

step "no OpenGL anywhere"
sh scripts/check_no_gl.sh

if [ "$TEST" = 1 ]; then
  step "host tests"
  cmake --preset host >/dev/null && cmake --build --preset host >/dev/null && ctest --preset host
fi

step "Vita build (app version $APP_VER)"
cmake --preset vita -DOSK_APP_VERSION="$APP_VER" -DOSK_RELEASE_VERSION="$VERSION" >/dev/null
cmake --build --preset vita
VPK="$ROOT/build/vita/engine/app/OpenSKVita.vpk"
[ -f "$VPK" ] || die "no VPK was built"
for f in sce_sys/param.sfo eboot.bin sce_sys/icon0.png sce_sys/livearea/contents/template.xml; do
  unzip -l "$VPK" "$f" >/dev/null || die "the VPK has no $f"
done

step "converters (universal: arm64 + x86_64, macOS 12+)"
TOOLS="osk-records osk-script osk-questai osk-env osk-sky osk-tex osk-world osk-anim osk-ragdoll osk-skin osk-mesh
osk-combatsnd osk-collision osk-physics osk-navmesh osk-navroute osk-chargen osk-audio osk-soundscape osk-doors osk-emittance osk-snow
osk-effpal osk-particles osk-castart osk-bodyfx osk-hud osk-oswz osk-skillsky osk-map osk-uirec osk-worldmap osk-lodsnow osk-occmesh osk-pvs
osk-actorlod osk-textail osk-pakorder osk-bsa osk-nifdump"
HB="$ROOT/build/release-host"
cmake -S "$ROOT" -B "$HB" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_DEPLOYMENT_TARGET=12.0 \
  "-DCMAKE_OSX_ARCHITECTURES=arm64;x86_64" -DOSK_SHIP_VERSION="$VERSION" >/dev/null
# shellcheck disable=SC2086
cmake --build "$HB" --target $TOOLS osk-view

step "assemble $STAGE"
rm -rf "$STAGE"
mkdir -p "$STAGE/bin" "$STAGE/lists" "$STAGE/scripts" "$STAGE/licenses"
for t in $TOOLS; do cp "$HB/tools/oskc/$t" "$STAGE/bin/"; done
cp "$HB/tools/osk-view" "$STAGE/bin/"
for f in "$STAGE"/bin/*; do
  { lipo "$f" -verify_arch arm64 && lipo "$f" -verify_arch x86_64; } || die "$f is not universal"
  codesign --force -s - "$f" 2>/dev/null
done
echo "$SHA" > "$STAGE/bin/BUILD_ID"
cp "$ROOT"/tools/oskc/lists/*.txt "$STAGE/lists/"
cp "$ROOT/scripts/convert_all.py" "$ROOT/scripts/convert_all.sh" "$ROOT/scripts/opensk_install.py" \
  "$ROOT/scripts/pak_missing.py" "$STAGE/scripts/"
cp "$VPK" "$STAGE/OpenSKVita.vpk"
cp "$ROOT/docs/INSTALL.md" "$STAGE/README.md"
cp "$ROOT/CONTROLS.md" "$STAGE/CONTROLS.md"
cp "$ROOT/LICENSE" "$STAGE/LICENSE"
cp "$ROOT/third_party/meshoptimizer/LICENSE.md" "$STAGE/licenses/meshoptimizer.md"
cp "$ROOT/third_party/stb/LICENSE.txt" "$STAGE/licenses/stb.txt"
echo "$VERSION ($SHA)" > "$STAGE/VERSION"
cat > "$STAGE/opensk-install" <<'SH'
#!/bin/sh
# OpenSK-Vita installer: run "sh opensk-install" in Terminal from this folder (or double-click "Install OpenSK-Vita.command").
cd "$(dirname "$0")" || exit 1
command -v python3 >/dev/null 2>&1 || { echo "Python 3 is needed: run 'xcode-select --install' once, then try again."; exit 1; }
exec python3 scripts/opensk_install.py "$@"
SH
cat > "$STAGE/Install OpenSK-Vita.command" <<'SH'
#!/bin/sh
# Double-click in Finder. If macOS refuses to open it: right-click it, choose Open, then Open again.
cd "$(dirname "$0")" || exit 1
command -v python3 >/dev/null 2>&1 || { echo "Python 3 is needed: run 'xcode-select --install' once, then try again."; read -r _; exit 1; }
python3 scripts/opensk_install.py
SH
chmod +x "$STAGE/opensk-install" "$STAGE/Install OpenSK-Vita.command" "$STAGE"/scripts/*.sh "$STAGE"/scripts/*.py

step "check the assembled release"
python3 "$STAGE/scripts/convert_all.py" --list >/dev/null
sh "$STAGE/scripts/convert_all.sh" --list >/dev/null
python3 -m py_compile "$STAGE/scripts/opensk_install.py" "$STAGE/scripts/convert_all.py" "$STAGE/scripts/pak_missing.py"
rm -rf "$STAGE/scripts/__pycache__"
(cd "$STAGE" && python3 scripts/opensk_install.py status >/dev/null) || die "the installer does not start"
for t in $TOOLS osk-view; do [ -x "$STAGE/bin/$t" ] || die "bin/$t missing"; done
case "$("$STAGE/bin/osk-bsa" 2>&1 || true)" in *usage*) ;; *) die "the converters do not run" ;; esac

step "package"
(cd "$STAGE" && find . -type f ! -name SHA256SUMS -print0 | LC_ALL=C sort -z | xargs -0 shasum -a 256 > SHA256SUMS)
ZIP="$DIST/$NAME-macos.zip"
rm -f "$ZIP"
ditto -c -k --keepParent "$STAGE" "$ZIP"
cp "$VPK" "$DIST/OpenSKVita-$VERSION.vpk"
ZIPS=("$NAME-macos.zip")

if [ "$WINDOWS" = 1 ]; then
  step "Windows converters (x86_64, MinGW-w64, Windows 10+)"
  WB="$ROOT/build/release-win"
  WDEPS="$ROOT/build/win-deps"
  "$ROOT/scripts/build_win_deps.sh" "$WDEPS"
  OSK_WIN_DEPS="$WDEPS" cmake -S "$ROOT" -B "$WB" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_TOOLCHAIN_FILE="$ROOT/cmake/mingw-w64-x86_64.cmake" -DOSK_SHIP_VERSION="$VERSION" >/dev/null
  # shellcheck disable=SC2086
  OSK_WIN_DEPS="$WDEPS" cmake --build "$WB" --target $TOOLS osk-view

  step "Windows Python $PY_WIN_VER (embeddable) + windows-curses"
  CACHE="$ROOT/build/win-deps-src"
  mkdir -p "$CACHE"
  fetch() {  # URL FILE SHA256
    [ -f "$2" ] || { curl -fsSL -o "$2.part" "$1" && mv "$2.part" "$2"; }
    echo "$3  $2" | shasum -a 256 -c - >/dev/null || { rm -f "$2"; die "hash mismatch: $2"; }
  }
  fetch "$PY_WIN_URL" "$CACHE/python-$PY_WIN_VER-embed-amd64.zip" "$PY_WIN_SHA256"
  fetch "$CURSES_URL" "$CACHE/$CURSES_WHL" "$CURSES_SHA256"

  WSTAGE="$DIST/$NAME-windows"
  rm -rf "$WSTAGE"
  mkdir -p "$WSTAGE/bin" "$WSTAGE/lists" "$WSTAGE/scripts" "$WSTAGE/licenses" "$WSTAGE/python"
  for t in $TOOLS; do cp "$WB/tools/oskc/$t.exe" "$WSTAGE/bin/"; done
  cp "$WB/tools/osk-view.exe" "$WSTAGE/bin/"
  # Without the runtime's debugging data (~13 MB -> ~1.5 MB each); the names of the functions stay, so that anybody who looks into
  # a program, an antivirus analyst for one, can see what it does.
  x86_64-w64-mingw32-strip --strip-debug "$WSTAGE"/bin/*.exe
  for f in "$WSTAGE"/bin/*.exe; do
    file "$f" | grep -q "PE32+ executable.*x86-64" || die "$f is not a 64-bit Windows program"
    if x86_64-w64-mingw32-objdump -p "$f" | grep -E "DLL Name: (libstdc|libgcc|libwinpthread|zlib)" >/dev/null; then
      die "$f needs a MinGW DLL (it must be linked statically)"
    fi
  done
  echo "$SHA" > "$WSTAGE/bin/BUILD_ID"
  cp "$ROOT"/tools/oskc/lists/*.txt "$WSTAGE/lists/"
  cp "$ROOT/scripts/convert_all.py" "$ROOT/scripts/opensk_install.py" "$ROOT/scripts/pak_missing.py" "$WSTAGE/scripts/"
  (cd "$WSTAGE/python" && unzip -q "$CACHE/python-$PY_WIN_VER-embed-amd64.zip" && unzip -q "$CACHE/$CURSES_WHL" '_curses*.pyd')
  cp "$WSTAGE/python/LICENSE.txt" "$WSTAGE/licenses/python.txt"
  unzip -p "$CACHE/$CURSES_WHL" '*/licenses/LICENSE' > "$WSTAGE/licenses/windows-curses.txt"
  cp "$VPK" "$WSTAGE/OpenSKVita.vpk"
  cp "$ROOT/docs/INSTALL.md" "$WSTAGE/README.md"
  cp "$ROOT/CONTROLS.md" "$WSTAGE/CONTROLS.md"
  cp "$ROOT/LICENSE" "$WSTAGE/LICENSE"
  cp "$ROOT/third_party/meshoptimizer/LICENSE.md" "$WSTAGE/licenses/meshoptimizer.md"
  cp "$ROOT/third_party/stb/LICENSE.txt" "$WSTAGE/licenses/stb.txt"
  { echo "zlib $(sed -n 's/^#define ZLIB_VERSION "\(.*\)"/\1/p' "$WDEPS/include/zlib.h") (statically linked into the"
    echo "converters): Copyright (C) 1995-2024 Jean-loup Gailly and Mark Adler, zlib license, https://zlib.net/zlib_license.html"
    echo "MinGW-w64 runtime (statically linked): https://www.mingw-w64.org, see its COPYING files"; } \
    > "$WSTAGE/licenses/zlib-and-mingw.txt"
  echo "$VERSION ($SHA)" > "$WSTAGE/VERSION"
  # Windows batch files want CRLF line ends.
  printf '%s\r\n' '@echo off' \
    'rem OpenSK-Vita installer: double-click this file. The plain commands: opensk-install.bat --help' \
    'cd /d "%~dp0"' \
    '"%~dp0python\python.exe" -X utf8 "%~dp0scripts\opensk_install.py" %*' \
    'if errorlevel 1 pause' > "$WSTAGE/Install OpenSK-Vita.bat"
  printf '%s\r\n' '@echo off' \
    'rem OpenSK-Vita installer, plain commands: opensk-install.bat status ^| convert ^| copy ^| verify ^| clean (--help)' \
    '"%~dp0python\python.exe" -X utf8 "%~dp0scripts\opensk_install.py" %*' > "$WSTAGE/opensk-install.bat"

  step "check the Windows release"
  for t in $TOOLS osk-view; do [ -f "$WSTAGE/bin/$t.exe" ] || die "bin/$t.exe missing"; done
  python3 -m py_compile "$WSTAGE/scripts/opensk_install.py" "$WSTAGE/scripts/convert_all.py"
  rm -rf "$WSTAGE/scripts/__pycache__"
  WINE="${OSK_WINE:-$(command -v wine || command -v wine64 || true)}"
  if [ -n "$WINE" ]; then  # Wine runs the Windows programs here: the converters, the bundled Python, the installer
    case "$(WINEDEBUG=-all "$WINE" "$WSTAGE/bin/osk-bsa.exe" 2>&1 || true)" in *usage*) ;; *) die "osk-bsa.exe does not run" ;; esac
    WINEDEBUG=-all "$WINE" "$WSTAGE/python/python.exe" "$WSTAGE/scripts/convert_all.py" --list >/dev/null ||
      die "the bundled Python does not run convert_all.py"
    WINEDEBUG=-all "$WINE" "$WSTAGE/python/python.exe" -c "import curses, ctypes, winreg" || die "the bundled Python has no curses"
  else
    echo "(no Wine: the Windows programs were not started; set OSK_WINE to test them)"
  fi

  step "package (Windows)"
  (cd "$WSTAGE" && find . -type f ! -name SHA256SUMS -print0 | LC_ALL=C sort -z | xargs -0 shasum -a 256 > SHA256SUMS)
  WZIP="$DIST/$NAME-windows.zip"
  rm -f "$WZIP"
  (cd "$DIST" && zip -qrX "$WZIP" "$NAME-windows")
  ZIPS+=("$NAME-windows.zip")
fi

(cd "$DIST" && shasum -a 256 "${ZIPS[@]}" "OpenSKVita-$VERSION.vpk" > "$NAME.sha256")
step "done"
for z in "${ZIPS[@]}"; do ls -la "$DIST/$z"; done
ls -la "$DIST/OpenSKVita-$VERSION.vpk" "$DIST/$NAME.sha256"
echo "build $SHA, app version $APP_VER"
