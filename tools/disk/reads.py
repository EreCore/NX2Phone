#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Which files did the phone read from the card? Project maintainer: EreCore (Dean Schroeder)
#   NX2SIM_BLK_TRACE=<trace> tools/dev/sim.sh ...                    writes down every access (kernel/blk.c)
#   reads.py <trace> root|data <folder with root.* or data.*> [from_ms to_ms]    names the files, the largest first
# Every 16 KiB it looks whom the block belongs to. The phone has to be ended for that.
import collections
import glob
import re
import subprocess
import sys
import tempfile

STEP, BLOCK = 16384, 4096


def debugfs(picture, command, numbers, pattern):
    answer = {}
    for i in range(0, len(numbers), 9000):      # so many fit into one command line
        text = subprocess.run(["debugfs", "-R", command + " " + " ".join(numbers[i:i + 9000]), picture],
                              capture_output=True, text=True, check=True).stdout
        answer.update(re.findall(pattern, text, re.M))
    return answer


def main():
    trace, disk, folder = sys.argv[1:4]
    from_, end = (int(sys.argv[4]), int(sys.argv[5])) if len(sys.argv) > 5 else (0, 1 << 62)
    spots, accesses, total_bytes = collections.Counter(), [], 0
    for line in open(trace):
        ms, name, offs, length, which = line.split()
        if which == "r" or name != disk or not from_ <= int(ms) <= end:      # r: only asked for, not from the card
            continue
        offs, length = int(offs), int(length)
        total_bytes += length
        accesses.append(offs // BLOCK)
        for s in range(offs, offs + length, STEP):
            spots[s // BLOCK] += min(STEP, offs + length - s)
    with tempfile.NamedTemporaryFile(suffix=".img") as picture:
        for part in sorted(glob.glob(f"{folder}/{disk}.[0-9][0-9][0-9]")):
            with open(part, "rb") as f:
                while chunk := f.read(1 << 24):
                    picture.write(chunk)
        picture.flush()
        belongs = debugfs(picture.name, "icheck", [str(b) for b in spots], r"^(\d+)\t(\d+)$")
        names = debugfs(picture.name, "ncheck", sorted(set(belongs.values())), r"^(\d+)\t(/.*)$")
    files, again, how_often = collections.Counter(), collections.Counter(), collections.Counter()
    owner_of = lambda block: names.get(belongs.get(str(block)), "(the file system itself)")
    for block, m in spots.items():
        files[owner_of(block)] += m
        again[owner_of(block)] += max(0, m - STEP)
    for block in accesses:
        how_often[owner_of(block)] += 1
    print(f"{disk}: {total_bytes / 2**20:.0f} MiB in {len(accesses)} accesses, read twice {sum(again.values()) / 2**20:.0f} MiB")
    for n, m in files.most_common(24):
        print(f"{m / 2**20:7.1f} MiB in {how_often[n]:5d}, again {again[n] / 2**20:6.1f}  {n}")


main()
