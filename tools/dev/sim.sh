#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# The whole phone in the simulator on the PC, operated like the console: NX2PHONE_IP=127.0.0.1 nx2phone.py ...
# Project maintainer: EreCore (Dean Schroeder)
#   sim.sh <folder with root.*> [folder with data.*] [work folder, default build-sim/phone]
# Runs in the foreground until "nx2phone.py quit". The work folder keeps its data; when it is new, it comes
# from the second folder. Both are only read. PROGRAM: another one than build-sim/s3/NX2Phone-Dev,
# MEM: memory of the game in MiB, default 6400 (the PC needs 10.5 GiB of free memory). ACCESSES=1: counts
# accesses through tagged addresses, at which the console crashes; at the end it has to say "TAGGED 0 accesses".
# As long as there is a file "net-off" in the work folder, the console has no Wi-Fi (as after sleep mode).
set -euo pipefail
Q=$(cd "$(dirname "$0")/../.." && pwd)
disk=${1:?folder with root.*} data=${2:-} a=${3:-$Q/build-sim/phone}
prog=${PROGRAM:-$Q/build-sim/s3/NX2Phone-Dev}
mkdir -p "$a/switch/NX2Phone/disk" "$a/switch/NX2Phone/bridge"
[ -z "$data" ] || [ -e "$a/switch/NX2Phone/disk/data.000" ] || cp --reflink=auto "$data"/data.[0-9][0-9][0-9] "$a/switch/NX2Phone/disk/"
for d in start.pak apps.pak start.ani; do
	rm -f "$a/switch/NX2Phone/disk/$d"; [ ! -e "$disk/$d" ] || cp --reflink=auto "$disk/$d" "$a/switch/NX2Phone/disk/"
done
cp "$("$Q/tools/dev/nx2phone.py" makekey)" "$a/switch/NX2Phone/bridge/key"
[ -z "${ACCESSES:-}" ] || export QEMU_EXTRA="$(ONLY_TAGS=1 ONLY_LINE=1 PROGRAM=$prog "$Q/tools/access/access.sh" x x)"
rm -f "$a/net-off"; export NX2SIM_NET_OFF="$a/net-off"
# On the console the memory is in pieces after a while: in run 0051 554 MiB were free, and the longest had 70.
export NX2SIM_LARGEST_MB=${LARGEST:-64@50}
export BRIDGE=1 S3_KEEP=1 NX2SIM_PROFILE=mkw-064 NX2SIM_MEM_MB=${MEM:-6400}
exec "$Q/tests/picture/s3.sh" "$prog" "$disk" "$a" "${RUN_SECONDS:-6000}"
