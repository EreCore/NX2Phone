#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""What each app needs from the system disk when it starts. Project maintainer: EreCore (Dean Schroeder)

  common_reads.py <trace> <marks> <list>

The simulator writes the trace (NX2SIM_BLK_TRACE, kernel/blk.c). The marks say for each start of an app at how many
lines of the trace it began and ended. The list gets the numbers of the chunks of 256 KiB that each of them
asked for, 4 bytes each, in the order of the first one: for startpack.py.
"""
import struct
import sys


def main():
    if len(sys.argv) != 4:
        raise SystemExit(__doc__)
    lines, tags = open(sys.argv[1]).read().splitlines(), [int(z) for z in open(sys.argv[2])]
    starts = []
    for offs, end in zip(tags[::2], tags[1::2]):
        chunks = {}
        for line in lines[offs:end]:
            _, disk, spot, length, which = line.split()
            if disk == "root" and which == "r":
                chunks |= dict.fromkeys(range(int(spot) >> 18, (int(spot) + int(length) - 1 >> 18) + 1))
        starts.append(chunks)
    listing = [k for k in starts[0] if all(k in s for s in starts[1:])]
    print(f"in common: {len(listing)} chunks, {len(listing) / 4:.0f} MiB; alone {', '.join(str(len(s)) for s in starts)}")
    if len(starts) < 2 or not 400 < len(listing) < 1400:
        raise SystemExit("that is not what each app needs")
    open(sys.argv[3], "wb").write(struct.pack(f"<{len(listing)}I", *listing))


main()
