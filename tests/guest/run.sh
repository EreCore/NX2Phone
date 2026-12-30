#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Starts a guest program in the simulator on its own copy of the test disk.
# Project maintainer: EreCore (Dean Schroeder)
#   run.sh <nx2run> <test disk> <work folder> <program in the guest> [arguments ...]
# Environment: NX2P_EMU (QEMU with options), NX2SIM_PROFILE, NX2RUN_COPY, RUN_END (expected exit status, default 0)
set -uo pipefail
run=$1 disk=$2 work=$3; shift 3
rm -rf "$work"; mkdir -p "$work/switch/NX2Phone/disk"
cp --reflink=auto "$disk"/root.* "$work/switch/NX2Phone/disk/" || exit 99
export NX2SIM_SD=$work NX2SIM_PROFILE=${NX2SIM_PROFILE:-mkw} NX2SIM_NO_NET=${NX2SIM_NO_NET-1}
timeout "${RUN_LIMIT:-50}" ${NX2P_EMU:-} "$run" "$@" > "$work/output.txt" 2>&1
rc=$?
tail -n 40 "$work/output.txt"
# what ends with a real memory fault in the simulator must not get to the console
if grep -qE ' (CRASH|FATAL) ' "$work"/NX2Diagnostics/NX2Phone/run-*/master.log 2>/dev/null; then
  grep -hE ' (CRASH|FATAL) ' "$work"/NX2Diagnostics/NX2Phone/run-*/master.log | head -5
  echo "CRASH in the log, exit status $rc"; exit 98
fi
[ $rc = "${RUN_END:-0}" ] || { echo "exit status $rc, expected ${RUN_END:-0}"; exit 1; }
