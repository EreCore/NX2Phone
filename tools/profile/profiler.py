#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Where do the instructions go? Assigns the counts of profile.c to libraries and functions.
Project maintainer: EreCore (Dean Schroeder)

  profiler.py <counts> <folder of the run> <program> [--from s] [--to s] [--in library] [-n lines] [--system folder]

The seconds count from the start of the program. --in shows the functions of one library, which it looks for in
--system (default: the package). Without --in: all libraries, the kernel and our runtime.
"""
import argparse, bisect, collections, os, pathlib, re, struct, subprocess, sys

a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
a.add_argument("counts"); a.add_argument("run", type=pathlib.Path); a.add_argument("program")
a.add_argument("--from", dest="from_", type=float, default=0); a.add_argument("--until", type=float, default=1e9)
a.add_argument("--in", dest="inside"); a.add_argument("-n", type=int, default=30)
a.add_argument("--system", type=pathlib.Path, default=pathlib.Path(__file__).resolve().parents[2] / "external/package")
o = a.parse_args()
nm = pathlib.Path(__file__).resolve().parents[2] / "external/toolchain/host/usr/bin/aarch64-linux-gnu-nm"
environment = dict(os.environ, LD_LIBRARY_PATH=str(nm.parent.parent / "lib"))

b = open(o.counts, "rb").read()
columns, step, *_ = struct.unpack_from("<4I", b)
record = struct.Struct(f"<QII{columns}I")
uses = [i for i in range(columns) if (i + 1) * step > o.from_ and i * step < o.until]


def names(file_name, dynamic):
	z = subprocess.run([nm, "-C", "-n", "--defined-only"] + (["-D"] if dynamic else []) + [file_name], capture_output=True, text=True, env=environment, errors="replace").stdout
	return [(int(x[0], 16), x[2]) for x in (l.split(None, 2) for l in z.splitlines()) if len(x) == 3 and x[1] in "tTwWiu"]


own = names(o.program, False)
offs = [x[0] for x in own]
stop = next(int(l.split()[0], 16) for l in subprocess.run([nm, o.program], capture_output=True, text=True, env=environment).stdout.splitlines() if l.endswith(" _end"))
kernel = [x for x in own if x[1] in ("_stext", "_etext", "lkl_start_kernel")]
loaded = []   # (begin, end, name), the newest wins
for z in open(o.run / "master.log", errors="replace"):
	if m := re.search(r"\[6001\] loaded (\S+) base=(0x[0-9a-f]+) span=(\d+)K", z):
		loaded.append((int(m[2], 16), int(m[2], 16) + int(m[3]) * 1024, m[1]))
if os.path.exists(o.counts + ".map"):   # libraries of the simulated machine
	for z in open(o.counts + ".map"):
		if (m := re.match(r"([0-9a-f]+)-([0-9a-f]+) \S+ \S+ \S+ \d+ +(/\S*aarch64\S*\.so\S*)", z)) and int(m[2], 16) > 0x7f0000000000:
			loaded.append((int(m[1], 16), int(m[2], 16), "(host) " + m[3].rsplit("/", 1)[-1]))
loaded.sort()
begin = [x[0] for x in loaded]
source = {}   # function of the runtime -> roughly where it belongs


def place(pc):
	if pc < stop:
		i = bisect.bisect_right(offs, pc) - 1
		return "(program)", own[i][1] if i >= 0 else "?"
	i = bisect.bisect_right(begin, pc) - 1
	while i >= 0 and i > bisect.bisect_right(begin, pc) - 40:
		if loaded[i][0] <= pc < loaded[i][1]:
			return loaded[i][2], pc - loaded[i][0]
		i -= 1
	return "(Mesa and libraries of the host)" if pc > 0x7f0000000000 or pc < 0x1000000000 else "(compiled code and others)", 0


total, per = 0, collections.Counter()
gradient = [0] * columns
for pc, n, _, *runs in record.iter_unpack(b[16:]):
	for i, l in enumerate(runs):
		gradient[i] += n * l
	w = n * sum(runs[i] for i in uses)
	if not w:
		continue
	total += w
	location, what = place(pc)
	if o.inside:
		if o.inside in location:
			per[what if isinstance(what, str) else (location, what)] += w
	else:
		per[location] += w
print("billion instructions per", step, "s:", " ".join(f"{v / 1e9:.1f}" for v in gradient))
print(f"in this window {total / 1e9:.1f} billion")
if o.inside and o.inside not in "(program)":
	tables, fresh = {}, collections.Counter()
	for (location, offset), w in per.items():
		if location not in tables:
			candidate = o.system / location.lstrip("/")
			for k in (*(pathlib.Path(__file__).parents[2] / "build-art/tree/out/soong/.intermediates").glob(f"art/*/{location.split('/')[-1][:-3]}/android_arm64*/unstripped/{location.split('/')[-1]}"), candidate):
				t = (names(k, False) or names(k, True)) if k.exists() else []
				if t:
					break
			tables[location] = ([x[0] for x in t], t)
		x, t = tables[location]
		i = bisect.bisect_right(x, offset) - 1
		fresh[t[i][1] if i >= 0 else f"{location}+{offset & ~0xfff:#x}"] += w
	per = fresh
for location, w in per.most_common(o.n):
	print(f"{w / 1e9:8.2f}  {100 * w / total:5.1f} %  {location[:150]}")
