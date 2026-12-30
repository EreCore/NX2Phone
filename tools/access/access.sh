#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Starts a program of the disk and checks each of its memory accesses against the page table.
# Project maintainer: EreCore (Dean Schroeder)
# Also counts accesses through addresses with something in the top byte: the console breaks off there.
# ONLY_TAGS=1 leaves out the check of pages and is much faster.
#   access.sh <disk folder> <program> [arguments]
set -euo pipefail
Q=$(cd "$(dirname "$0")/../.." && pwd); T=${NX2P_TOOLS:-$Q/external/toolchain/host/usr/bin}
b=$Q/build-access; mkdir -p "$b"
head=$b/qemu-plugin.h; version=$(LD_LIBRARY_PATH=$T/../lib "$T/qemu-aarch64" --version | sed -n '1s/.*version //p')
[ -s "$head" ] || curl -fsS -A fetch -o "$head" "https://gitlab.com/qemu-project/qemu/-/raw/v$version/include/plugins/qemu-plugin.h"
[ "$b/access.so" -nt "$Q/tools/access/access.c" ] ||
  cc -shared -fPIC -O2 -Wall -Wno-unused-parameter -I"$b" $(pkg-config --cflags glib-2.0) -o "$b/access.so" "$Q/tools/access/access.c"
r=${PROGRAM:-$Q/build-sim/rt/nx2run}; [ -z "${GRAPHICS:-}" ] || r=$Q/build-sim/tests/picture/nx2run_gl   # with Mesa, see sim_run.sh
sym() { LD_LIBRARY_PATH=$T/../lib "$T/aarch64-linux-gnu-nm" "$r" | awk -v s="$1" '$3==s{print "0x"$1}' | head -1; }
[ -n "$(sym bucket)" ] || { echo "bucket is missing in $r" >&2; exit 2; }
export NX2RUN=$r QEMU_EXTRA="-plugin $b/access.so,bucket=$(sym bucket),host=$(sym _end)${ONLY_TAGS:+,tags=1}"
[ -z "${ONLY_LINE:-}" ] || { echo "$QEMU_EXTRA"; exit 0; }   # for tests/picture/s3.sh, with PROGRAM=<the program of the stage>
exec "$Q/tools/disk/sim_run.sh" "$@"
