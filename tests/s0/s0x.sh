#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Goes through S0X like a person at the console: start, confirm the next test, start again after each
# end, until all tests have a result. Checks what is on the "card" after that.
# Project maintainer: EreCore (Dean Schroeder)
#   s0x.sh <NX2Phone-S0X> <folder>      environment: NX2P_EMU (QEMU with options)
set -uo pipefail
prog=$1 d=$2 errors=0
rm -rf "$d"; mkdir -p "$d"
say() { echo "ERROR: $*"; errors=1; }
ulimit -c 0
starts=0
while [ $starts -lt 30 ]; do
  starts=$((starts+1))
  # when none is open any more, a person only wants to see the result and leave
  keys=AA+; [ -s "$d/s0x.txt" ] && ! grep -q ' open ' "$d/s0x.txt" && keys=+
  NX2P_KEYS=$keys timeout 40 ${NX2P_EMU:-} "$prog" "$d" > "$d/start-$starts.txt" 2>&1
  rc=$?
  [ $rc = 124 ] && say "start $starts hangs"
  grep -qE ' (open|started) ' "$d/s0x.txt" || break
done
echo "$starts Starts"; cat "$d/s0x.txt"
grep -qE ' (open|started) ' "$d/s0x.txt" && say "not all tests have a result"
# each dead run has to get a finding from the next start, with the right test
dead=0
while read -r name fate run; do
  [ "$name" = n_lines ] && continue
  folder=$(ls -d "$d"/run-$(printf %04d "$run")-S0X-* 2>/dev/null | head -1)
  [ -n "$folder" ] || { say "$name: run $run is missing"; continue; }
  case $fate in
    killed|delivered)
      dead=$((dead+1))
      grep -q "S0X test      $name, run" "$folder/99_crash_dump.log" || say "$name: the finding does not name the test ($folder)"
      grep -q "open step     S0X.CRASH.${name^^}: $name:" "$folder/99_crash_dump.log" || say "$name: the open step is missing or wrong"
      grep -q "black box: snapshot" "$folder/99_crash_dump.log" || say "$name: the black box is missing"
      grep -q "Project maintainer: EreCore (Dean Schroeder)" "$folder/99_crash_dump.log" || say "$name: the credit is missing" ;;
    returned|reported) grep -qE "S0X.CRASH.${name^^} +OK" "$folder/master.log" || say "$name: the log does not say how it ended" ;;
    skipped) ;;
    *) say "$name: $fate" ;;
  esac
done < "$d/s0x.txt"
[ $dead -ge 6 ] || say "only $dead dead runs, at least 6 expected"
grep -q "no progress for" "$d"/run-*/99_crash_dump.log || say "the watchdog did not report the hang"
grep -q '^n_lines 200 200$' "$d/s0x.txt" || say "the series of lines was not found"
[ -e "$d/active.run" ] && say "active.run is still there after a clean end"
last=$(cat "$d/LATEST.txt")
python3 -I - "$last/environment.json" <<'P' || say "environment.json"
import json,sys
v=json.load(open(sys.argv[1]))['values']
assert v['m1.null_read']['value'] in ('killed','delivered') and len([k for k in v if k.startswith('m1.')])==11
P
# no gap in the numbers of any run
for m in "$d"/run-*/master.log; do
  awk '{ if (match($0, /\] #[0-9]+ /)) { n = substr($0, RSTART+3, RLENGTH-4) + 0; if (n != last + 1) { print FILENAME ": gap after " last; exit 1 } last = n } }' "$m" || errors=1
done
[ $errors = 0 ] && echo OK
exit $errors
