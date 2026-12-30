#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# The unchanged init.rc of the phone on the disk "core": how far does it get, and does
# off on the way? Project maintainer: EreCore (Dean Schroeder)
#   core.sh <nx2run> <disk folder> <work folder>
# There is no Java on this disk, so the Zygote is missing. SurfaceFlinger has no graphics here.
set -uo pipefail
Q=$(cd "$(dirname "$0")/../.." && pwd)
export NX2RUN=$1 WORK=$3 LIMIT=80 NX2RUN_KERNEL_MB=512 NX2RUN_KERNEL_ARGS="androidboot.hardware=nx2 androidboot.selinux=permissive loglevel=8"
"$Q/tools/disk/sim_run.sh" "$2" /vendor/bin/nx2start -i -t 35 > "$3.txt" 2>&1; rc=$?
l=$(ls "$3"/NX2Diagnostics/NX2Phone/run-*/master.log | tail -1)
errors=0
# one after the other, each mark behind the one before
tags=("nx2apex: [0-9]+ modules in place, 0 errors \(bootstrap\)" "ueventd: Coldboot took" "starting service 'vold'" "starting service 'keystore2'"
  "vdc keymaster earlyBootEnded\)' \(pid [0-9]+\) exited with status 0" "nx2apex: apexservice knows [0-9]+ modules" '"apexd.status", "activated"'
  "mainline_aconfigd_init' \(pid [0-9]+\) exited with status 0" "derive_sdk' \(pid [0-9]+\) exited with status 0"
  "cryptfs init_user0\)' \(pid [0-9]+\) exited with status 0" "derive_classpath' \(pid [0-9]+\) exited with status 0"
  "Wait for property 'odsign.key.done=1' took" "apexd-snapshotde' \(pid [0-9]+\) exited with status 0" "processing action \(load-bpf-programs\)"
  "NetBpfLoad: Loaded total objects" "'bpfloader' \(pid [0-9]+\) exited with status 0" "netd1shot' \(pid [0-9]+\) exited with status 0"
  "processing action \(zygote-start\)" "processing action \(boot\)")
n=0
for m in "${tags[@]}"; do
  z=$(tail -n +$((n + 1)) "$l" | grep -nE -m1 -- "$m" | cut -d: -f1)
  if [ -n "$z" ]; then n=$((n + z)); echo "ok    $(sed -n "${n}p" "$l" | sed -E 's/^\[ *([0-9.]+)\].*/\1/')  $m"; else echo "MISSING $m"; errors=1; fi
done
# sound service and media reader: open
if grep -E 'is ended by signal' "$l" | grep -vE 'signal 9:|/system/bin/(surfaceflinger|audioserver|mediaextractor)\)'; then echo "CRASHED, see tools/names.py $l"; errors=1; fi
for d in netd statsd vold keystore2 installd lmkd gpu idmap2d storaged incidentd mediametrics; do
  grep -qE "started service '$d' has pid" "$l" || { echo "MISSING service $d"; errors=1; }
  if grep -E "Service '$d' \(pid [0-9]+\) (exited|received SIG(ABRT|SEGV))" "$l" | head -1; then echo "ENDED service $d"; errors=1; fi
done
echo "nx2start ended: $rc"
exit $errors
