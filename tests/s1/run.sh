#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# NX2Phone-S1 in the simulator: all of it, or with an end in the middle of a test and a second start.
# Project maintainer: EreCore (Dean Schroeder)
#   run.sh <NX2Phone-S1> <test disk> <work folder> [test in which the game ends] [list in the guest]
set -uo pipefail
prog=$1 disk=$2 work=$3 end=${4:-} list=${5:-}
rm -rf "$work"; mkdir -p "$work/switch/NX2Phone/disk"
cp --reflink=auto "$disk"/root.* "$work/switch/NX2Phone/disk/" || exit 99
export NX2SIM_SD=$work NX2SIM_PROFILE=${NX2SIM_PROFILE:-mkw} NX2SIM_DATA=${NX2SIM_DATA:-anywhere} NX2SIM_NO_NET=1 NX2P_KEYS=+ ${list:+NX2P_S1_LIST=$list}
logs=$work/NX2Diagnostics/NX2Phone
start() { ${NX2P_EMU:-} "$prog" "$logs" > "$work/output-$1.txt" 2>&1; }
if [ -n "$end" ]; then
  NX2P_S1_DIE=$end start 1; [ $? = 9 ] || { echo "did not end in $end"; tail -5 "$work/output-1.txt"; exit 1; }
  start 2; rc=$?
  tail -8 "$work/output-2.txt"
  grep -q "^$end crash " "$logs/s1.txt" || { echo "$end is not in s1.txt as a crash"; exit 1; }
  grep -qE ' (open|started|fail|timeout) ' "$logs/s1.txt" && { grep -E ' (open|started|fail|timeout) ' "$logs/s1.txt"; exit 1; }
  [ $rc = 1 ]; exit
fi
start 1; rc=$?
tail -14 "$work/output-1.txt"
grep -hE ' (CRASH|FATAL) ' "$logs"/run-*/master.log | head -5
exit $rc
