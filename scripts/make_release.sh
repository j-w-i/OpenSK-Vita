#!/usr/bin/env bash
# Builds a user release: the VPK, the converters for macOS (Apple silicon + Intel, macOS 12 or newer), the installer and
# its guide, as dist/OpenSK-Vita-VERSION-macos.zip (+ the VPK on its own and SHA256SUMS).
#
#   scripts/make_release.sh [--version 0.1.0] [--allow-dirty] [--test] [--out DIR]
#
#   --version V     release version (default: the latest git tag vX.Y.Z, else 0.1.0); the VPK's app version is
#                   MAJOR.MINOR as NN.NN (param.sfo APP_VER)
#   --allow-dirty   build from uncommitted changes (the build id then ends in "+"); refused otherwise, so every
#                   release maps to one commit
#   --test          also build and run the host tests (ctest --preset host) first
#   --out DIR       default dist/
#
# Contains no game data: users convert their own copy of Skyrim with the installer (scripts/opensk_install.py).
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
VERSION="" DIRTY=0 TEST=0 DIST="$ROOT/dist"
while [ $# -gt 0 ]; do
  case "$1" in
    --version) VERSION="$2"; shift ;;
    --allow-dirty) DIRTY=1 ;;
    --test) TEST=1 ;;
    --out) DIST="$2"; shift ;;
    -h|--help) awk 'NR > 1 && /^#/ { sub(/^# ?/, ""); print; next } NR > 1 { exit }' "$0"; exit 0 ;;
    *) echo "make_release: unknown option $1" >&2; exit 2 ;;
  esac
  shift
done
die() { echo "make_release: $*" >&2; exit 1; }
[ "$(uname)" = Darwin ] || die "builds the macOS release: run it on a Mac"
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
cmake --preset vita -DOSK_APP_VERSION="$APP_VER" >/dev/null
cmake --build --preset vita
VPK="$ROOT/build/vita/engine/app/OpenSKVita.vpk"
[ -f "$VPK" ] || die "no VPK was built"
for f in sce_sys/param.sfo eboot.bin sce_sys/icon0.png sce_sys/livearea/contents/template.xml; do
  unzip -l "$VPK" "$f" >/dev/null || die "the VPK has no $f"
done

step "converters (universal: arm64 + x86_64, macOS 12+)"
TOOLS="osk-records osk-script osk-questai osk-env osk-sky osk-tex osk-world osk-anim osk-ragdoll osk-skin osk-mesh
osk-combatsnd osk-collision osk-navmesh osk-navroute osk-chargen osk-audio osk-soundscape osk-doors osk-emittance osk-snow
osk-effpal osk-particles osk-hud osk-oswz osk-skillsky osk-map osk-uirec osk-worldmap osk-lodsnow osk-occmesh osk-pvs
osk-actorlod osk-textail osk-pakorder osk-bsa osk-nifdump"
HB="$ROOT/build/release-host"
cmake -S "$ROOT" -B "$HB" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_DEPLOYMENT_TARGET=12.0 \
  "-DCMAKE_OSX_ARCHITECTURES=arm64;x86_64" >/dev/null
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
cp "$ROOT/scripts/convert_all.sh" "$ROOT/scripts/opensk_install.py" "$ROOT/scripts/pak_missing.py" "$STAGE/scripts/"
cp "$VPK" "$STAGE/OpenSKVita.vpk"
cp "$ROOT/docs/INSTALL.md" "$STAGE/README.md"
cp "$ROOT/CONTROLS.md" "$STAGE/CONTROLS.md"
cp "$ROOT/third_party/meshoptimizer/LICENSE.md" "$STAGE/licenses/meshoptimizer.md"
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
bash "$STAGE/scripts/convert_all.sh" --list >/dev/null
python3 -m py_compile "$STAGE/scripts/opensk_install.py" "$STAGE/scripts/pak_missing.py"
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
(cd "$DIST" && shasum -a 256 "$NAME-macos.zip" "OpenSKVita-$VERSION.vpk" > "$NAME.sha256")
step "done"
ls -la "$ZIP" "$DIST/OpenSKVita-$VERSION.vpk" "$DIST/$NAME.sha256"
echo "build $SHA, app version $APP_VER"
