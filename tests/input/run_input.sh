#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Runs sim_input_runner on an isolated copy of test-disk and fails on CRASH/FATAL.
# Project maintainer: EreCore (Dean Schroeder)
set -uo pipefail
run=$1 disk=$2 work=$3; shift 3
rm -rf "$work"; mkdir -p "$work/switch/NX2Phone/disk"
cp --reflink=auto "$disk"/root.* "$work/switch/NX2Phone/disk/" || exit 99
export NX2SIM_SD=$work NX2SIM_PROFILE=${NX2SIM_PROFILE:-mkw} NX2SIM_NO_NET=${NX2SIM_NO_NET-1}
timeout "${RUN_LIMIT:-50}" ${NX2P_EMU:-} "$run" "$@" > "$work/output.txt" 2>&1
rc=$?
cat "$work/output.txt"
if grep -qE ' (CRASH|FATAL) ' "$work"/NX2Diagnostics/NX2Phone/run-*/master.log 2>/dev/null; then
  grep -hE ' (CRASH|FATAL) ' "$work"/NX2Diagnostics/NX2Phone/run-*/master.log | head -5
  echo "CRASH in the log, exit status $rc"
  exit 98
fi
[ $rc = "${RUN_END:-0}" ] || { echo "exit status $rc, expected ${RUN_END:-0}"; exit 1; }
