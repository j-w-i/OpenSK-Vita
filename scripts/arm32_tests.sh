#!/usr/bin/env bash
# Builds the host code for 32-bit ARM Linux with the Vita's data model (cmake/arm-linux-gnueabihf.cmake) and runs the
# fast tests under qemu-user: finds what the 64-bit computer builds hide, such as pointer sizes, alignment, NEON paths and
# the Vita's small thread stacks.
#   scripts/arm32_tests.sh [ctest options]     e.g. scripts/arm32_tests.sh -R 'asset|save'
#   OSK_ARM32_JOBS=N (default 4), OSK_ARM32_NATIVE=1 to use this Linux machine's own cross compiler
#   OSK_ARM32_DATA=FOLDER also runs the tests that need converted data, which is mounted read-only
# Works in Docker (tests/arm32/Dockerfile), with the build in build/arm32.
set -euo pipefail
cd "$(dirname "$0")/.."
jobs=${OSK_ARM32_JOBS:-4}
if [ "${OSK_ARM32_NATIVE:-0}" != 1 ]; then
  docker info >/dev/null 2>&1 || { echo "arm32_tests: Docker is not running" >&2; exit 2; }
  docker build -q -t opensk-arm32 tests/arm32 >/dev/null
  tty=(); [ -t 1 ] && tty=(-t)
  data=(); [ -n "${OSK_ARM32_DATA:-}" ] && data=(-v "$OSK_ARM32_DATA":/data:ro -e OSK_DATA=/data -e OSK_REAL_DATA=/data)
  exec docker run --rm --init ${tty[@]+"${tty[@]}"} ${data[@]+"${data[@]}"} -v "$PWD":/src -w /src -e OSK_ARM32_NATIVE=1 -e OSK_ARM32_JOBS="$jobs" \
    opensk-arm32 scripts/arm32_tests.sh "$@"
fi
export QEMU_CPU=cortex-a9 # for the programs the tests start themselves
export QEMU_STACK_SIZE=262144 # the main thread's stack on the Vita (thread_host.c gives the others theirs)
[ -f build/arm32/build.ninja ] || cmake --preset arm32
cmake --build --preset arm32 -j "$jobs"
ctest --preset arm32 --no-tests=error -j "$jobs" "$@"
