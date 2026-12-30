#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Start the original services and our own in the simulator, without init (tests/picture/services.c).
# Project maintainer: EreCore (Dean Schroeder)
#   tools/bionic/probe.sh <disk> [seconds] [more programs ...]
set -euo pipefail
Q=$(cd "$(dirname "$0")/../.." && pwd); disk=$1 s=${2:-4}; shift; [ $# -gt 0 ] && shift
NX2RUN=$Q/build-sim/tests/gralloc/nx2run_gfx COPY=$Q/build-sim/guest-bin/picture_services=/data/picture_services LIMIT=${LIMIT:-55} \
  "$Q/tools/disk/sim_run.sh" "$disk" /data/picture_services "$s" "$@"
