#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# The same source on the Linux of this PC and on our runtime: the output has to be the same.
# For the PC it is compiled for its own processor: QEMU checks pointers itself, and more coarsely than Linux.
# Project maintainer: EreCore (Dean Schroeder)
#   compare.sh <run.sh> <nx2run> <test disk> <work folder> <source> <program in the guest>
set -uo pipefail
runner=$1 nx2run=$2 disk=$3 work=$4 pc=$5 guest=$6
mkdir -p "$work"
command -v cc >/dev/null || { echo "no compiler for this PC"; exit 77; }
cc -O1 -w -pthread -o "$work.pc" "$pc" || exit 1
"$work.pc" > "$work.pc.txt"; echo "PC: $? $(tail -1 "$work.pc.txt")"
"$runner" "$nx2run" "$disk" "$work" "$guest" > "$work.run.txt"; rc=$?
grep -E ' = -?[0-9]+$| calls, ' "$work/output.txt" > "$work.guest.txt"
echo "Guest: $rc $(tail -1 "$work.guest.txt")"
diff <(sed 's/^ERROR //' "$work.pc.txt") <(sed 's/^ERROR //' "$work.guest.txt") | head -40
[ "${PIPESTATUS[0]}" = 0 ] && [ $rc = 0 ]
