#!/usr/bin/env bash
# Builds the Windows (MinGW-w64, x86_64) libraries the host tools need, from pinned source with a checked hash, into
# build/win-deps (or $1): zlib. Used by scripts/make_release.sh and cmake/mingw-w64-x86_64.cmake.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
DEPS="${1:-$ROOT/build/win-deps}"
ZLIB_VER=1.3.1
ZLIB_SHA256=9a93b2b7dfdac77ceba5a558a580e74667dd6fede4585b91eefb60f03b72df23
CC=x86_64-w64-mingw32-gcc
AR=x86_64-w64-mingw32-ar
command -v "$CC" >/dev/null || { echo "build_win_deps: $CC not found (brew install mingw-w64)" >&2; exit 1; }
[ -f "$DEPS/lib/libz.a" ] && [ -f "$DEPS/include/zlib.h" ] && exit 0
SRC="$ROOT/build/win-deps-src"
mkdir -p "$SRC" "$DEPS/lib" "$DEPS/include"
TGZ="$SRC/zlib-$ZLIB_VER.tar.gz"
if [ ! -f "$TGZ" ]; then
  curl -fsSL -o "$TGZ.part" "https://github.com/madler/zlib/releases/download/v$ZLIB_VER/zlib-$ZLIB_VER.tar.gz"
  mv "$TGZ.part" "$TGZ"
fi
echo "$ZLIB_SHA256  $TGZ" | shasum -a 256 -c - >/dev/null || { rm -f "$TGZ"; echo "build_win_deps: zlib hash mismatch" >&2; exit 1; }
rm -rf "$SRC/zlib-$ZLIB_VER"
tar -xzf "$TGZ" -C "$SRC"
make -C "$SRC/zlib-$ZLIB_VER" -f win32/Makefile.gcc PREFIX=x86_64-w64-mingw32- libz.a >/dev/null
cp "$SRC/zlib-$ZLIB_VER/libz.a" "$DEPS/lib/"
cp "$SRC/zlib-$ZLIB_VER/zlib.h" "$SRC/zlib-$ZLIB_VER/zconf.h" "$DEPS/include/"
echo "build_win_deps: zlib $ZLIB_VER -> $DEPS"
