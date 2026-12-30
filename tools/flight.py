#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Reads 05_flight.bin: what did the programs do before the game ended?
Project maintainer: EreCore (Dean Schroeder)

  flight.py <folder of the run> [-n events] [-f tid] [-s seconds before the end] [--short]
"""
import argparse, bisect, collections, pathlib, re, struct, sys

KINDS = ("?", "call", "return", "run", "park", "map", "mapped", "unmap", "unmapped", "protect", "protected", "op", "disk",
         "disk-done", "thread", "frame", "data", "data-free", "note", "vm-pc", "vm-addr", "vm-len", "vm-arg", "from", "ioctl", "gl", "name", "named")
a = argparse.ArgumentParser()
a.add_argument("run", type=pathlib.Path); a.add_argument("-n", type=int, default=40)
a.add_argument("-f", type=int); a.add_argument("-s", type=float); a.add_argument("--short", action="store_true")
o = a.parse_args()

names = {}
for head in ("/usr/include/asm-generic/unistd.h",):
    if pathlib.Path(head).exists():
        for m in re.finditer(r"#define __NR(?:3264)?_(\w+)\s+(\d+)", open(head).read()):
            names.setdefault(int(m[2]), m[1])
loaded = []
log = o.run / "master.log"
if log.exists():
    for z in open(log, errors="replace"):
        m = re.match(r"\[ *([\d.]+)\].*\[6001\] loaded (\S+) base=(0x[0-9a-f]+) span=(\d+)K", z)
        if m:
            loaded.append((float(m[1]), int(m[3], 16), int(m[4]) * 1024, m[2].split("/")[-1]))

def place(adr, t):
    for time_, base, span, name in reversed(loaded):
        if time_ <= t + 0.05 and base <= adr < base + span:
            return "%s+%#x" % (name, adr - base)
    return "%#x" % adr

raw = (o.run / "05_flight.bin").read_bytes()
e = sorted((x for x in struct.iter_unpack("<QQIHBB", raw[: len(raw) // 24 * 24]) if x[2]), key=lambda x: x[2])
if not e:
    sys.exit("no events")
time_ = [x[0] / 1e9 for x in e]
gaps = sum(1 for x, y in zip(e, e[1:]) if y[2] != x[2] + 1) + sum(1 for x in e if not x[4])
print("%d events from %.3f to %.3f s, %d gaps" % (len(e), min(time_), max(time_), gaps))

name_of, part = {}, collections.defaultdict(bytes)
for x in e:
    if x[4] == KINDS.index("name"): part[x[3]] += x[1].to_bytes(8, "little").rstrip(b"\0")
    elif x[4] == KINDS.index("named"): name_of[x[1]] = part.pop(x[3], b"?").decode("latin1")

def text(x):
    t, arg, nr, tid, which, _ = x
    name = KINDS[which] if which < len(KINDS) else str(which)
    if name == "call": w = names.get(arg, str(arg))
    elif name == "return": w = str(arg - (1 << 64) if arg >> 63 else arg) if arg >> 63 or arg < 1 << 32 else "%#x" % arg
    elif name in ("from", "vm-pc"): w = place(arg, t / 1e9)
    elif name == "gl": w = name_of.get(arg, "%#x" % arg)
    elif name == "name": w = arg.to_bytes(8, "little").rstrip(b"\0").decode("latin1")
    elif name == "ioctl": w = "fd %d request %#x" % (arg >> 32, arg & 0xffffffff)
    elif name in ("map", "unmap", "protect", "data", "data-free"): w = "%#x %d KiB" % ((arg & (1 << 40) - 1) << 12, (arg >> 40) * 4)
    else: w = "%#x" % arg
    return "%11.6f #%-8d tid %-4d %-9s %s" % (t / 1e9, nr, tid, name, w)

choice = [x for x in e if (o.f is None or x[3] == o.f) and (o.s is None or x[0] / 1e9 >= max(time_) - o.s)]
if not o.short:
    print("--- the last ones"); print("\n".join(text(x) for x in choice[-o.n:]))
last = {}
for x in e:
    if KINDS[x[4]] in ("from", "call", "return", "gl") if x[4] < len(KINDS) else False:
        last.setdefault(x[3], {})[KINDS[x[4]]] = x
print("--- the last of each thread (ms before the end)")
for tid, d in sorted(last.items(), key=lambda p: -max(x[2] for x in p[1].values()))[:60 if not o.short else 12]:
    j = max(d.values(), key=lambda x: x[2]); c, r, f = d.get("call"), d.get("return"), d.get("from")
    print("tid %-4d %9.1f  %-8s %-22s from %s%s" % (tid, (max(time_) - j[0] / 1e9) * 1e3, "waits" if c and (not r or r[2] < c[2]) else "busy",
          names.get(c[1], c[1]) if c else "-", place(f[1], f[0] / 1e9) if f else "-", ", last " + text(d["gl"]).split()[-1] if "gl" in d else ""))
z = collections.Counter(names.get(x[1], x[1]) for x in e if x[4] == 1)
g = collections.Counter(name_of.get(x[1], hex(x[1])) for x in e if x[4] == KINDS.index("gl"))
if g: print("--- %d graphics calls, most of them: %s" % (sum(g.values()), ", ".join("%s %d" % p for p in g.most_common(6))))
print("--- %d calls, most of them: %s" % (sum(z.values()), ", ".join("%s %d" % p for p in z.most_common(8))))
