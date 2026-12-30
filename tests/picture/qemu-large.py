#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: GPL-2.0-or-later
# A copy of qemu-aarch64 with more memory for translated code. Project maintainer: EreCore (Dean Schroeder)
#   qemu-large.py <qemu-aarch64> <copy>
# For a single program QEMU takes 128 MiB at most (tcg/region.c, DEFAULT_CODE_GEN_BUFFER_SIZE) and throws
# everything away when it is full. Here all programs of the phone run in one: it translated from the start
# over and over. There is no switch for it. Only that one number is changed, in its two places, and nothing if
# what is around it is not exactly what is known.
import os
import sys

from_, to_ = sys.argv[1:3]
b = bytearray(open(from_, "rb").read())
spots = (bytes.fromhex("b800000008" "4829d3" "4839c3" "480f47d8"), 1), (bytes.fromhex("6690" "bb00000008" "e9"), 3)
for pattern, location in spots:
	if b.count(pattern) != 1:
		raise SystemExit("this QEMU is not known, it stays as it is")
	i = b.index(pattern) + location
	b[i:i + 4] = (1 << 30).to_bytes(4, "little")
fresh = "%s.%d" % (to_, os.getpid())      # several tests may do this at the same time
with open(fresh, "wb") as f:
	f.write(b)
os.chmod(fresh, 0o755)
os.replace(fresh, to_)
