#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# No program may use an address with something in its top byte: Linux lets the
# processor ignore it, Horizon ends the game. Bionic's allocator did so.
# Without /proc the runtime does not know the name of the library ("fd 3"). It must not
# happen then either: a shell in foreign mounts ended the console that way (runs 39 and 40).
# Project maintainer: EreCore (Dean Schroeder)
#   tags.sh <disk with bionic programs> <work folder>
set -uo pipefail
Q=$(cd "$(dirname "$0")/../.." && pwd)
run() {   # <work folder> <name under which the library has to be loaded> <program ...>
  local a=$1 name=$2 r; shift 2
  LIMIT=100 WORK=$a "$Q/tools/access/access.sh" "$disk" "$@" > "$a.txt" 2>&1; r=$?
  grep -E 'TAGGED|ACCESSES' "$a.txt" | head -5; grep -hoE '\[602[12]\].*' "$a"/NX2Diagnostics/NX2Phone/run-*/master.log
  [ $r = 0 ] && grep -q '^TAGGED 0 accesses' "$a.txt" && grep -qhE "\[6021\] $name: " "$a"/NX2Diagnostics/NX2Phone/run-*/master.log
}
disk=$1
run "$2" '.*/libc\.so' /system/bin/toybox true & follower=$!
run "$2-without-proc" 'fd [0-9]+' /system/bin/sh -c '/system/bin/toybox umount -l /proc; exec /system/bin/toybox true' & without=$!
good=0; wait $follower || { echo "ERROR with /proc"; good=1; }; wait $without || { echo "ERROR without /proc"; good=1; }
exit $good
