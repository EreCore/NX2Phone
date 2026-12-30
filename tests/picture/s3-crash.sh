#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# When the game ends in a step of S3, the next start repeats it and watches, and the one
# after that goes on. When it ends with the first picture, the last thing before it is in the flight recorder, also
# when the card is as slow as on the console. Project maintainer: EreCore (Dean Schroeder)
#   s3-crash.sh <NX2Phone-S3> <disk> <work folder> [step]
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd); step=${4:-bionic}; d=$3/NX2Diagnostics/NX2Phone
export NX2P_S1_DIE=$step NX2SIM_CARD_US=3400
run() { S3_KEEP=$1 "$here/s3.sh" "$2" "$3" "$4" "$5" >/dev/null 2>&1; grep -h "^$step " "$d"/s3-*.txt; }
rm -rf "$3"; a=$(run 1 "$1" "$2" "$3" 40); first=$(ls -d "$d"/run-* | tail -1); b=$(run 1 "$1" "$2" "$3" 40)
printf '1: %s\n2: %s\n' "$a" "$b"
if [ "$step" = first_picture ]; then   # this one is not repeated
  [[ $a == "$step started "*" 0" && $b == "$step crash "*" 0" ]] || exit 1
else
  c=$(run 1 "$1" "$2" "$3" 12); echo "3: $c"
  [[ $a == "$step started "*" 0" && $b == "$step started "*" 1" && $c == "$step crash "* ]] || exit 1
fi
[ "$step" = first_picture ] || exit 0
python3 -I - "$first" "$here/../../tools/flight.py" <<'E'
import re, subprocess, sys
lines = [float(m[1]) for z in open(sys.argv[1] + "/master.log", errors="replace") if (m := re.match(r"\[ *([\d.]+)\]", z))]
t = subprocess.run([sys.executable, "-I", sys.argv[2], sys.argv[1], "--short"], capture_output=True, text=True, check=True).stdout
print(t[:900]); stop = float(re.search(r"to ([\d.]+) s, 0 gaps", t)[1])
print("last event %.3f s, last line of the log %.3f s" % (stop, max(lines)))
sys.exit(stop < max(lines) - 0.02)
E
