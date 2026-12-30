#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# The self-check of page rights: silent when everything is right, and it names the page when the
# system keeps the right to write from an image. Project maintainer: EreCore (Dean Schroeder)
#   rights.sh <nx2run> <disk with bionic programs> <work folder>
set -uo pipefail
Q=$(cd "$(dirname "$0")/../.." && pwd); export NX2RUN=$1 NX2_TRACE=1 NX2_VERIFY=1 LIMIT=50
number() { grep -hc '\[3090\]' "$1"/NX2Diagnostics/NX2Phone/run-*/master.log; }
WORK=$3-good "$Q/tools/disk/sim_run.sh" "$2" /system/bin/toybox true >/dev/null 2>&1; r=$?
NX2SIM_LOSE_W=1 WORK=$3-bad "$Q/tools/disk/sim_run.sh" "$2" /system/bin/toybox true >/dev/null 2>&1
g=$(number "$3-good") s=$(number "$3-bad")
grep -h '\[3090\]' "$3-bad"/NX2Diagnostics/NX2Phone/run-*/master.log | head -2 | cut -c1-220
echo "without a fault: result $r, $g messages; with a fault: $s messages"
[ $r = 0 ] && [ "$g" = 0 ] && [ "$s" -gt 0 ]
