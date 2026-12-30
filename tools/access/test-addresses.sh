#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Exercise the real plugin on AArch64 register-offset loads in both operand orders.
set -euo pipefail
Q=$(cd "$(dirname "$0")/../.." && pwd)
T=${NX2P_TOOLS:-$Q/external/toolchain/host/usr/bin}
a=$(mktemp -d)
trap 'rm -rf "$a"' EXIT
cat >"$a/test.s" <<'ASM'
.global _start, bucket
.text
_start:
	adr x8, bucket
	mov x9, #-8
	ldr x0, [x9, x8]
	ldr x0, [x8, x9]
	ldr x0, [x8, w9, sxtw]
	mov x10, #0xab00000000000000
	add x11, x8, x10
	ldr x0, [x11]
	ldr x0, [x11, x9]
	ldr x0, [x9, x11]
	ldr x0, [x8, x10]
	mov x12, #0x1800000000000000
	ldr x0, [x8, x12, lsl #3]
	mov x0, #0
	mov x8, #93
	svc #0
.data
.balign 16
.quad 0
bucket: .quad 0
ASM
"$T/aarch64-linux-gnu-as" -o "$a/test.o" "$a/test.s"
"$T/aarch64-linux-gnu-ld" -o "$a/test" "$a/test.o"
flags=$(ONLY_TAGS=1 ONLY_LINE=1 PROGRAM="$a/test" "$Q/tools/access/access.sh" x x)
# This standalone test has no host runtime to exclude.
LD_LIBRARY_PATH="$T/../lib" "$T/qemu-aarch64" ${flags/,host=0x*/,host=1,tags=1} "$a/test" 2>"$a/out"
cat "$a/out"
grep -q '^BASIS 4 tagged, 1 of them only the offset, 2 only with the index, 0 not readable' "$a/out"
grep -q '^TAGGED 5 accesses .* 5 places' "$a/out"
