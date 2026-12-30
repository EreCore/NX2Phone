#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""What does a program spend its time on while it starts? Reads 05_flight.bin of a run with "record on".
Project maintainer: EreCore (Dean Schroeder)

  waiting.py <folder of the run> [-v from] [-b to]        each program that begins with execve in that time
  waiting.py <folder of the run> -t tid [-v from] [-b to]  one thread in detail, with its longest single calls

For each thread: time in system calls (by call), computing between them, and parked (waits for a place or an event).
"""
import argparse, collections, pathlib, re, struct

ART = {1: "call", 2: "return", 3: "run", 4: "park", 12: "disk", 13: "disked"}
a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
a.add_argument("run", type=pathlib.Path); a.add_argument("-t", type=int)
a.add_argument("-v", type=float, default=0); a.add_argument("-b", type=float, default=1e9); a.add_argument("-n", type=int, default=14)
o = a.parse_args()
names = {}
for m in re.finditer(r"#define __NR(?:3264)?_(\w+)\s+(\d+)", open("/usr/include/asm-generic/unistd.h").read()):
	names.setdefault(int(m[2]), m[1])
raw = (o.run / "05_flight.bin").read_bytes()
e = sorted((x for x in struct.iter_unpack("<QQIHBB", raw[:len(raw) // 24 * 24]) if x[2]), key=lambda x: x[2])
print("%d events, %.2f to %.2f s, %d gaps" % (len(e), min(x[0] for x in e) / 1e9, max(x[0] for x in e) / 1e9,
      sum(1 for x, y in zip(e, e[1:]) if y[2] != x[2] + 1)))
thread = collections.defaultdict(list)
for t, arg, nr, tid, which, _ in e:
	if which in (1, 2, 3, 4) and o.v <= t / 1e9 <= o.b:
		thread[tid].append((t / 1e9, ART[which], arg))


def times_(z):
	"""(time per call, number, computing, single ones)"""
	total, number, single, busy, current_call = collections.Counter(), collections.Counter(), [], 0.0, None
	since = z[0][0]
	for t, which, arg in z:
		if which == "call":
			if current_call is None:
				busy += t - since
			current_call = (t, arg)
		elif which == "return" and current_call:
			n = names.get(current_call[1], str(current_call[1]))
			total[n] += t - current_call[0]; number[n] += 1; single.append((t - current_call[0], current_call[0], n, arg)); current_call = None; since = t
	return total, number, busy, single


if o.t:
	s, n, r, x = times_(thread[o.t])
	print("computes %.0f ms, in calls %.0f ms" % (r * 1e3, sum(s.values()) * 1e3))
	for k, v in s.most_common(o.n): print("  %8.1f ms %6d times %s" % (v * 1e3, n[k], k))
	print("the longest single ones:")
	for d, t, k, w in sorted(x, reverse=True)[:o.n]: print("  %8.1f ms ab %.3f s %s = %s" % (d * 1e3, t, k, w - (1 << 64) if w >> 63 else w))
else:
	for tid, z in sorted(thread.items(), key=lambda p: p[1][0][0]):
		ex = [t for t, which, arg in z if which == "call" and arg == 221]
		if not ex: continue
		z = [x for x in z if x[0] >= ex[-1]]
		s, n, r, _ = times_(z)
		print("tid %-5d from %6.2f s on: computes %5.0f ms, calls %5.0f ms: %s" % (tid, ex[-1], r * 1e3, sum(s.values()) * 1e3,
		      ", ".join("%s %.0f (%d)" % (k, v * 1e3, n[k]) for k, v in s.most_common(5))))
