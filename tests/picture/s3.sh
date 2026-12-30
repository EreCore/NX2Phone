#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# NX2Phone-S3 or -S4 in the simulator, with Mesa instead of the console: from the start to an orderly end.
# Project maintainer: EreCore (Dean Schroeder)
#   s3.sh <NX2Phone-S3> <disk> <work folder> [seconds until the plus button, default 60]
# CPU: the processor for QEMU. The default has no signed return addresses, "signed" has them.
# GRAPHICS: by default llvmpipe of Mesa 25.0.7 draws. Closer to the console are, both with
# Mesa 26.2.2 (tools/simgraphics/fetch.py console):
#   console   Zink as there, but on Lavapipe. The pictures are right.
#   chip      Zink on NVK as there, with its shader compiler, on an imitated chip
#             (tools/simgraphics/chip.sh). It draws nothing, the pictures stay black.
# Passes when there were pictures, no service crashed and the program ended cleanly.
set -uo pipefail
prog=$1 disk=$2 work=$3 seconds=${4:-60}
cpu=${CPU:-cortex-a78ae}; [ "$cpu" = signed ] && cpu=max,pauth-impdef=on,sve=off,sme=off
Q=$(cd "$(dirname "$0")/../.." && pwd)
T=${NX2P_TOOLS:-$Q/external/toolchain/host/usr/bin}
M=$Q/external/tools/mesa-arm64/usr
driver=llvmpipe before=()
if [ -n "${GRAPHICS:-}" ]; then
  M=${M%/usr}-console/usr driver=zink K=$(realpath "$M/..")
  case $GRAPHICS in
    console) export VK_DRIVER_FILES=$K/lavapipe.json LIBGL_ALWAYS_SOFTWARE=true ;;
    chip) export VK_DRIVER_FILES=$K/chip/nvk.json NOUVEAU_CHIPSET=17b NVK_I_WANT_A_BROKEN_VULKAN_DRIVER=1 MESA_SHADER_CACHE_DISABLE=true
          [ -e "$K/chip/chip.so" ] || { echo "the chip is missing: tools/simgraphics/chip.sh" >&2; exit 99; }
          before=(-E "LD_PRELOAD=$K/chip/chip.so") ;;
    *) echo "there is no GRAPHICS=$GRAPHICS" >&2; exit 99 ;;
  esac
  [ -e "$VK_DRIVER_FILES" ] || { echo "Mesa 26.2.2 is missing: tools/simgraphics/fetch.py console" >&2; exit 99; }
  export VK_LOADER_LAYERS_DISABLE='*' MESA_LOADER_DRIVER_OVERRIDE=zink
else
  export LIBGL_ALWAYS_SOFTWARE=true
fi
[ -n "${S3_KEEP:-}" ] || rm -rf "$work"   # otherwise with the notes of the run before
mkdir -p "$work/switch/NX2Phone/disk"
cp --reflink=auto "$disk"/root.* "$work/switch/NX2Phone/disk/" || exit 99
# the phone's data stays from run to run as long as the folder stays
[ ! -e "$disk/data.000" ] || [ -e "$work/switch/NX2Phone/disk/data.000" ] || cp --reflink=auto "$disk/data.000" "$work/switch/NX2Phone/disk/" || exit 99
export NX2SIM_SD=$work NX2SIM_PROFILE=${NX2SIM_PROFILE:-mkw} NX2SIM_DATA=anywhere NX2P_KEYS="$seconds++"
[ -n "${BRIDGE:-}" ] || export NX2SIM_NO_NET=1   # BRIDGE=1: the PC can connect (tools/dev)
export EGL_PLATFORM=surfaceless GALLIUM_DRIVER=$driver LP_NUM_THREADS=${LP_NUM_THREADS:-6}
export __EGL_VENDOR_LIBRARY_DIRS=$M/share/glvnd/egl_vendor.d LIBGL_DRIVERS_PATH=$M/lib/aarch64-linux-gnu/dri
export MESA_SHADER_CACHE_DIR=$(dirname "$work")/mesa-cache-$driver LD_LIBRARY_PATH=$T/../lib
mkdir -p "$MESA_SHADER_CACHE_DIR"
q=$(dirname "$work")/qemu-aarch64-large   # with room for the translated code of all programs
[ "$q" -nt "$T/qemu-aarch64" ] || "$(dirname "$0")/qemu-large.py" "$T/qemu-aarch64" "$q" || q=$T/qemu-aarch64
# A whole phone takes up to 8 GiB. Three side by side filled the memory of a PC with 32 GiB on 26 December 2026,
# and the kernel ended programs. So only one of them runs at a time, and it does not get beyond its limit.
limit=()
if [ "${NX2SIM_MEM_MB:-0}" -ge 4000 ]; then
  exec 8> "${XDG_RUNTIME_DIR:-/tmp}/nx2phone-simulator.lock"; flock 8
  free=$(awk '/MemAvailable/ { print int($2 / 1024) }' /proc/meminfo)
  [ "$free" -ge 10500 ] || { echo "A phone needs 10.5 GiB of free memory, there are $free MiB" >&2; exit 98; }
  ! systemd-run --user --scope --quiet true 2> /dev/null || limit=(systemd-run --user --scope --quiet -p MemoryMax=10G -p MemorySwapMax=0 --)
fi
"${limit[@]}" "$q" ${QEMU_EXTRA:-} -cpu "$cpu" "${before[@]}" -L "$T/../aarch64-linux-gnu" \
  -E "LD_LIBRARY_PATH=$T/../aarch64-linux-gnu/lib:$T/../aarch64-linux-gnu/lib64:$M/lib/aarch64-linux-gnu" \
  "$prog" "$work/NX2Diagnostics/NX2Phone" > "$work/output.txt" 2>&1; rc=$?
tail -12 "$work/output.txt"
r=$(ls -d "$work"/NX2Diagnostics/NX2Phone/run-* | tail -1)
grep -hE ' (CRASH|FATAL) ' "$r/master.log" | head -5
grep -hoE 's[345]\.[a-z0-9_.]+=[^|]*' "$r/master.log" | sort -u
ls "$r" | grep -c bmp
exit $rc
