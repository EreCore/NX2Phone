#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Builds NX2Phone. Project maintainer: EreCore (Dean Schroeder)
#   tools/build/build.sh host|sim|switch2|all [cmake target ...]
set -euo pipefail
Q=$(cd "$(dirname "$0")/../.." && pwd)
export DEVKITPRO=${DEVKITPRO:-$Q/external/toolchain/opt/devkitpro}
export PATH=$DEVKITPRO/devkitA64/bin:$DEVKITPRO/tools/bin:$PATH
JOBS=${JOBS:-8}
what=${1:-all}
[ $# -gt 0 ] && shift
targets=()
for z in "$@"; do targets+=(--target "$z"); done
one() {
  local t=$1 b=$Q/build-$1 extra=()
  case $t in
    host) ;;
    sim) extra=(-DCMAKE_TOOLCHAIN_FILE="$Q/cmake/aarch64-linux-gnu.cmake") ;;
    switch2) extra=(-DCMAKE_TOOLCHAIN_FILE="$DEVKITPRO/libounce/cmake/Switch2.cmake") ;;
    *) echo "unknown target: $t" >&2; exit 2 ;;
  esac
  cmake -S "$Q" -B "$b" -DNX2P_TARGET="$t" "${extra[@]}" | grep -E 'NX2Phone|rror' || true
  cmake --build "$b" -j"$JOBS" "${targets[@]}"
}
if [ "$what" = all ]; then for t in host sim switch2; do one $t; done; else one "$what"; fi
