#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Multitasking proof in the MKW sandbox (guest side: guest/nx2-multitask.sh).
#   gfx/tests/run-multitask.sh apps|firefox|firefox-konsole|firefox-desktop|menu OUTDIR [SECONDS]
# A private reflink of sandbox/sd per run; evidence in OUTDIR: run.log (with
# NX2SIM_STATS), mt.log, kwin.log, final.ppm, the session's diagnostics log.
# NX2SIM_DATA=anywhere: guest data from the heap as on the console (the MKW
# console uses only that mode; the sandbox's MKW default is the data window).
# NX2_MT_BIN=DIR: nx2fb and nx2run from DIR instead of build-sim (a saved
# build for before/after runs); NX2_MT_SD=DIR instead of sandbox/sd;
# NX2_MT_ARGS: further arguments for the guest script (firefox-desktop:
# "kio|wrapper [STACK_KIB]").
set -euo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
mode=${1:?apps|firefox|firefox-konsole|firefox-desktop|menu}
out=$(realpath -m "${2:?output directory}")
secs=${3:-$(case $mode in firefox-desktop) echo 560 ;; firefox*) echo 320 ;; menu) echo 320 ;; *) echo 220 ;; esac)}
qemu=("$root/toolchain/host/usr/bin/qemu-aarch64-static" -cpu cortex-a78ae)
fb=${NX2_MT_BIN:+$NX2_MT_BIN/nx2fb}
run=${NX2_MT_BIN:+$NX2_MT_BIN/nx2run}
fb=${fb:-$root/build-sim/gfx/nx2fb}
run=${run:-$root/build-sim/rt/nx2run}
mkdir -p "$out"
rm -rf "$out/sd"
cp -a --reflink=always "${NX2_MT_SD:-$root/sandbox/sd}" "$out/sd"
rm -f "$out"/sd/NX2Diagnostics/NX2PC/session-*.log
export NX2SIM_SD=$out/sd NX2SIM_PROFILE=mkw NX2SIM_NO_NET=1 NX2SIM_STATS=1
ulimit -c 0
cd "$out"
NX2RUN_COPY="$root/gfx/tests/guest/nx2-multitask.sh=/usr/local/bin/nx2-multitask.sh" \
	timeout 120 "${qemu[@]}" "$run" /usr/bin/true >prepare.log 2>&1
# pictures while the programs run (window evidence) and after they ended;
# menu: Plasma's launcher opened (favorites), then its System category
if [[ $mode == menu ]]; then
	shots="150:click:30,690;156:shot:$out/launcher.ppm;158:click:74,455;164:shot:$out/launcher-system.ppm;166:key:1;"
	shots+="200:shot:$out/t200.ppm;$((secs - 10)):shot:$out/t$((secs - 10)).ppm;"
else
	shots=$(for t in 60 100 140 180 $((secs - 10)); do printf '%d:shot:%s/t%03d.ppm;' "$t" "$out" "$t"; done)
fi
export NX2FB_SCRIPT=${NX2FB_SCRIPT:-$shots}
export NX2FB_CHECK=/tmp/nx2-mt-ok NX2FB_EXPECT="multitask-$mode"$'\n'
export NX2FB_SAVE="/tmp/nx2-mt.log=$out/mt.log,/tmp/kwin.log=$out/kwin.log,/tmp/nx2-mt-firefox.log=$out/firefox.log,/tmp/nx2-mt-menu.txt=$out/menu.txt,/var/log/nx2linux-caches.log=$out/caches.log"
rc=0
timeout "$((secs + 180))" "${qemu[@]}" "$fb" \
	"/usr/lib/nx2linux/nx2-desktop.sh /usr/local/bin/nx2-multitask.sh $mode ${NX2_MT_ARGS:-}" "$secs" "$out/final.ppm" \
	>run.log 2>&1 || rc=$?
cat $(ls -tr "$out"/sd/NX2Diagnostics/NX2PC/session-*.log) >"$out/session.log" 2>/dev/null || true
rm -rf "$out/sd"
echo "nx2fb exit $rc"
grep '^NX2SIM_STATS {"phase":"end"' run.log | python3 -c '
import json, sys
for line in sys.stdin:
    d = json.loads(line.split(" ", 1)[1])
    print("threads_peak %d, RAM peak %.0f MiB, enomem %d, eresource %d, elimit %d, images %d/%d, threads at end %d" % (
        d["threads_peak"], d["ram_peak_bytes"] / 2**20, d["enomem"], d["eresource"], d["elimit"],
        d["images"], d["images_peak"], d["threads"]))'
grep -E 'nx2fb: (check file|picture|before/after|program stopped)' run.log || true
exit "$rc"
