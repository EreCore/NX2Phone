#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Starts a program on a disk of disk.py in the simulator, always on a copy.
# Project maintainer: EreCore (Dean Schroeder)
#   sim_run.sh <disk folder> check                   compare each file with its attributes in the kernel
#   sim_run.sh <disk folder> <program> [arguments]    start any program of the disk
# Environment: NX2RUN (runtime, default: our own build), LIMIT (seconds, default 55),
#           COPY (file on the PC=path in the guest[,...]), WORK (work folder, stays then),
#           CPU (processor for QEMU, default cortex-a78ae; it has no pointer signatures, the console does),
#           GRAPHICS=llvmpipe|softpipe (nx2run_gl with Mesa instead of nx2run), PICTURES (folder for the pictures)
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd); Q=$(cd "$here/../.." && pwd)
disk=$(cd "${1:?disk folder}" && pwd); shift
[ $# -gt 0 ] || { sed -n 5,6p "$0"; exit 2; }
T=${NX2P_TOOLS:-$Q/external/toolchain/host/usr/bin}
if [ -z "${NX2RUN:-}" ]; then
  for NX2RUN in "$Q/build-sim/rt/nx2run" "$Q/build/rt/nx2run"; do [ -x "$NX2RUN" ] && break; done
fi
qemu=()
if [ -n "${GRAPHICS:-}" ]; then
  NX2RUN=$Q/build-sim/tests/picture/nx2run_gl M=$Q/external/tools/mesa-arm64/usr
  export EGL_PLATFORM=surfaceless LIBGL_ALWAYS_SOFTWARE=true GALLIUM_DRIVER=$GRAPHICS LP_NUM_THREADS=${LP_NUM_THREADS:-6}
  export __EGL_VENDOR_LIBRARY_DIRS=$M/share/glvnd/egl_vendor.d LIBGL_DRIVERS_PATH=$M/lib/aarch64-linux-gnu/dri
  export MESA_SHADER_CACHE_DIR=${MESA_SHADER_CACHE_DIR:-$Q/build-sim/mesa-cache}
  mkdir -p "$MESA_SHADER_CACHE_DIR"
  qemu=(-L "$T/../aarch64-linux-gnu" -E "LD_LIBRARY_PATH=$T/../aarch64-linux-gnu/lib:$T/../aarch64-linux-gnu/lib64:$M/lib/aarch64-linux-gnu")
  if [ -n "${PICTURES:-}" ]; then mkdir -p "$PICTURES"; export NX2SIM_PICTURES=$PICTURES; fi
fi
[ -x "$NX2RUN" ] || { echo "nx2run is missing, first: tools/build/build.sh sim nx2run" >&2; exit 2; }
if [ -n "${WORK:-}" ]; then rm -rf "$WORK"; mkdir -p "$WORK"
else WORK=$(mktemp -d "$disk/.run-XXXXXX"); trap 'rm -rf "$WORK"' EXIT; fi
mkdir -p "$WORK/switch/NX2Phone/disk"
cp --reflink=auto "$disk"/root.[0-9][0-9][0-9] "$WORK/switch/NX2Phone/disk/"
copies=${COPY:-}
if [ "$1" = check ]; then
  g=$Q/build-package/check_disk
  if [ ! -x "$g" ] || [ "$here/guest/check_disk.c" -nt "$g" ]; then
    mkdir -p "$Q/build-package"
    "$T/aarch64-linux-gnu-gcc" -std=gnu11 -O2 -Wall -Wextra -march=armv8.2-a+crypto -static-pie -fPIE -o "$g" "$here/guest/check_disk.c"
  fi
  copies="$g=/tmp/check_disk,$disk/contents.tsv=/tmp/contents.tsv${copies:+,$copies}"
  set -- /tmp/check_disk /tmp/contents.tsv
fi
export NX2SIM_SD=$WORK NX2SIM_PROFILE=${NX2SIM_PROFILE:-mkw} NX2SIM_DATA=${NX2SIM_DATA:-anywhere} NX2SIM_NO_NET=1 NX2RUN_COPY=$copies
export LD_LIBRARY_PATH=$T/../lib
rc=0
timeout "${LIMIT:-55}" "$T/qemu-aarch64" -cpu "${CPU:-cortex-a78ae}" ${QEMU_EXTRA:-} "${qemu[@]}" "$NX2RUN" "$@" || rc=$?
log=$(ls "$WORK"/NX2Diagnostics/NX2Phone/run-*/master.log 2>/dev/null | tail -1 || true)
if [ -n "$log" ] && grep -qE ' (CRASH|FATAL) ' "$log"; then
  grep -hE ' (CRASH|FATAL) ' "$log" | head -5; echo "CRASH in the log, exit status $rc"; exit 98
fi
exit $rc
