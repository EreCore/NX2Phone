#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# The first start of the phone, done on the PC. After that there is a /data beside the disk with which it begins on the
# console as it does the second time. Project maintainer: EreCore (Dean Schroeder)
#   first_start.sh <NX2Phone-S5 of the simulator> <folder with root.* and data.000> [seconds at most, default 900]
#
# At the first start Android creates its directories and wakes each app once, more than twenty programs one
# after the other. On the console it could hardly be used for minutes because of that (run 0021). It has to be
# exactly the disk that is delivered: Android remembers what is on it, and begins again otherwise.
set -euo pipefail
Q=$(cd "$(dirname "$0")/../.." && pwd); prog=$(realpath "$1") disk=$(realpath "$2") s=${3:-900}
a=$(mktemp -d -p "${TMPDIR:-$Q/build-package}" first-start-XXXX); trap 'rm -rf "$a"' EXIT
export NX2SIM_PROFILE=mkw-064 NX2SIM_MEM_MB=${MEM:-6650}   # what the console has left for programs
export NX2SIM_INPUT="@$a/commands"
log() { ls "$a"/run/NX2Diagnostics/NX2Phone/run-*/master.log 2> /dev/null | tail -1; }
came() { until l=$(log) && [ -n "$l" ] && [ "$l" != "${before:-}" ] && grep -qs "$1" "$l"; do sleep 2; done; }
command() { printf '%s\n' "$1" >> "$a/commands"; sleep "${2:-1}"; }
run() { "$Q/tests/picture/s3.sh" "$prog" "$disk" "$a/run" "$s" > "$a/run.txt" 2>&1 || { tail -5 "$a/run.txt" >&2; echo "The first start failed ($1)." >&2; exit 1; }; }
trap 'kill ${helper:-} 2> /dev/null || true; rm -rf "$a"' EXIT
# The phone's storage would grow by a gigabyte at once otherwise (kernel/grow.c). It should do so only on the card.
mkdir -p "$a/run/switch/NX2Phone"; echo off > "$a/run/switch/NX2Phone/disk-limit.txt"; export S3_KEEP=1
: > "$a/commands"
( came 'Displayed com.android.launcher3'
  # a piece for the music app as soon as the user's files can be reached; music and gallery may read them
  came 'FuseDaemon: Starting fuse'; sleep 5
  command 'sh cp "/system_ext/media/NX2Phone Test Tone.wav" /storage/emulated/0/Music/' 2
  command 'sh am broadcast -a android.intent.action.MEDIA_SCANNER_SCAN_FILE -d "file:///storage/emulated/0/Music/NX2Phone%20Test%20Tone.wav"' 2
  command 'sh pm grant org.lineageos.twelve android.permission.READ_MEDIA_AUDIO'
  command 'sh pm grant org.lineageos.glimpse android.permission.READ_MEDIA_IMAGES'
  command 'sh pm grant org.lineageos.glimpse android.permission.READ_MEDIA_VIDEO'
  # It is done when no app was woken for a minute.
  n=-1; while m=$(grep -c 'Start proc' "$(log)"); [ "$m" != "$n" ]; do n=$m; sleep 60; done
  command quit ) &
helper=$!
run "the first time"
l=$(ls -d "$a"/run/NX2Diagnostics/NX2Phone/run-* | tail -1)/master.log
missing() { echo "First start: $1" >&2; cp "$l" "$Q/build-package/first-start-failed.log"; exit 1; }
grep -q 'Displayed com.android.launcher3' "$l" || missing "the home screen did not come"
! grep -qE '\[9010\]|\[7013\]|no progress for' "$l" || missing "a program crashed, or it stood still"
! grep -q 'imageless running' "$l" || missing "Java runs without the compiled code"
grep -qE 'STOP +OK +ret=.*until /data was put away' "$l" || missing "/data was not put away in order"
e2fsck -fn "$a/run/switch/NX2Phone/disk/data.000" > "$a/fsck.txt" 2>&1 || { tail -4 "$a/fsck.txt" >&2; missing "the file system of /data is not in order"; }
first=$l
# The second start, as the console does it. What it needs from the system disk, one after the other, is written down:
# that becomes the start file start.pak, which a thread of its own reads ahead (kernel/pack.h). Then the music app plays the test piece:
# so it shows that a sound gets through from the file to the output. What is delivered is the data from before.
cp --reflink=auto "$a/run/switch/NX2Phone/disk/data.000" "$a/data.done"
before=$l; : > "$a/commands"
# At last two small apps start, each with an empty file cache. What both need from the system disk, each app
# needs: that becomes apps.pak and stays in the console's memory (kernel/blk.c, struct kept).
( came 'Displayed com.android.launcher3'; came 'FuseDaemon: Starting fuse'; sleep 5
  command 'sh am start -a android.intent.action.VIEW -t audio/x-wav -d "file:///storage/emulated/0/Music/NX2Phone%20Test%20Tone.wav"' 26
  for app in com.android.deskclock/.DeskClock com.android.calculator2/.Calculator; do
    command 'sh input keyevent 3; am force-stop com.android.deskclock; am force-stop com.android.calculator2' 4
    command 'sh echo 3 > /proc/sys/vm/drop_caches' 1
    wc -l < "$a/trace" >> "$a/marks"; command "sh am start -n $app" 9; wc -l < "$a/trace" >> "$a/marks"
  done
  command quit ) &
helper=$!
export NX2SIM_BLK_RECORD="$a/order" NX2SIM_BLK_TRACE="$a/trace"; : > "$a/trace"
run "the second time"
l=$(log)
grep -q 'Displayed com.android.launcher3' "$l" || missing "the home screen did not come the second time"
! grep -qE '\[9010\]|\[7013\]|no progress for|imageless running' "$l" || missing "the second start had errors"
grep -qE '\[18013\] a sound of [0-9]{3,} ms' "$l" || missing "there was no sound"
[ ! -e "$a/run/switch/NX2Phone/disk/data.001" ] || missing "/data has grown and does not fit into one file any more"
[ -s "$a/order" ] || missing "the order of the start was not written down"
[ "$(grep -cE 'Displayed com.android.(deskclock|calculator2)/' "$l")" -ge 2 ] || missing "the two apps for apps.pak did not come"
# only what came until shortly after the home screen: first all numbers, then the time for each
python3 -I - "$a/order" "$(grep 'Displayed com.android.launcher3' "$l" | head -1 | sed -E 's/^\[ *([0-9]+).*/\1/')" <<'P'
import struct, sys
b = open(sys.argv[1], "rb").read()
n = len(b) // 8
numbers, times_ = struct.unpack(f"<{n}I", b[:4 * n]), struct.unpack(f"<{n}I", b[4 * n:])
listing = [k for k, z in zip(numbers, times_) if z < (int(sys.argv[2]) + 5) * 1000]
open(sys.argv[1], "wb").write(struct.pack(f"<{len(listing)}I", *listing))
P
"$Q/tools/disk/startpack.py" "$disk" "$a/order"
"$Q/tools/disk/common_reads.py" "$a/trace" "$a/marks" "$a/common"
"$Q/tools/disk/startpack.py" "$disk" "$a/common" apps.pak
mv "$a/data.done" "$disk/data.000"
echo "First start done: $(grep -c 'Start proc' "$first") programs, $(tail -1 "$a/fsck.txt")"
