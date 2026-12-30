#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# When the phone does not start, the reason is still on the last screen: with a game that gives too little, and
# when the disk is missing. Another game that gives as much as Mario Kart World is not refused (run 0095).
# Project maintainer: EreCore (Dean Schroeder)
#   refuse.sh <NX2Phone> <work folder>
set -uo pipefail
prog=$1 folder=$2 rc=0
Q=$(cd "$(dirname "$0")/../.." && pwd)
T=${NX2P_TOOLS:-$Q/external/toolchain/host/usr/bin}
M=$Q/external/tools/mesa-arm64/usr
run() {   # run <profile>: what the last screen says
  local a=$folder/$1; rm -rf "$a"; mkdir -p "$a/switch/NX2Phone/disk"
  NX2SIM_SD=$a NX2SIM_PROFILE=$1 NX2SIM_DATA=anywhere NX2SIM_NO_NET=1 NX2P_KEYS=1++ timeout 40 \
    env LD_LIBRARY_PATH="$T/../lib" "$T/qemu-aarch64" -cpu cortex-a78ae -L "$T/../aarch64-linux-gnu" \
    -E "LD_LIBRARY_PATH=$T/../aarch64-linux-gnu/lib:$T/../aarch64-linux-gnu/lib64:$M/lib/aarch64-linux-gnu" \
    "$prog" "$a/NX2Diagnostics/NX2Phone" > "$a/output.txt" 2>&1
  echo "ended with $?"
  sed -n '/write environment.json/,$p' "$a"/NX2Diagnostics/NX2Phone/run-*/master.log | grep -aoP 'S5\.SCREEN +INFO +\K.*'
}
stands() { grep -qF "$2" <<< "$1" || { echo "MISSING: $2"; rc=1; }; }
small=$(run small); echo "$small"
stands "$small" "too little memory: 3285 MB"; stands "$small" "start Mario Kart World"; stands "$small" "ended with 1"
other=$(run game); echo "$other"
stands "$other" "A disk is missing"; stands "$other" "copy the whole folder again"
! grep -qE "no picture" <<< "$other$small" || { echo "WRONG: the reason was lost"; rc=1; }
exit $rc
