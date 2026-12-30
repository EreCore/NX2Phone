#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: GPL-2.0-or-later
# The class paths of the phone system as derive_classpath works them out at every start, from the
# descriptions (classpaths/*.pb) in the package: the boot image has to be compiled for exactly this list.
# Project maintainer: EreCore (Dean Schroeder)
#   classpath.py <package> boot|systemserver|single [--without <module>]...
import argparse
import glob
import os

SDK = 37
ART = "/apex/com.android.art/etc/classpaths/"


def number(b, i):
	r = s = 0
	while True:
		c = b[i]
		i += 1
		r |= (c & 127) << s
		s += 7
		if c < 128:
			return r, i


def fields(b):
	i = 0
	while i < len(b):
		k, i = number(b, i)
		if k & 7 == 0:
			v, i = number(b, i)
		elif k & 7 == 2:
			n, i = number(b, i)
			v, i = b[i:i + n], i + n
		else:
			raise SystemExit(f"unknown field {k:#x}")
		yield k >> 3, v


def paths(package, file_name, which, without=()):
	"""The JARs of one kind: ART's first, then the system's, then the modules' by name."""
	module = sorted(glob.glob(f"{package}/apex/*/etc/classpaths/{file_name}"))
	first = [package + ART + file_name, f"{package}/system/etc/classpaths/{file_name}"] if file_name.startswith("boot") else \
		[f"{package}/system/etc/classpaths/{file_name}"]
	out = []
	for f in first + [m for m in module if m not in first]:
		if any(f"/apex/{o}/" in f for o in without):
			continue
		with open(f, "rb") as h:
			for _, jar in fields(h.read()):
				d = dict(fields(jar))
				from_, end = d.get(3, b"").decode(), d.get(4, b"").decode()
				if d.get(2, 0) != which or (from_.isdigit() and int(from_) > SDK) or (end.isdigit() and int(end) < SDK):
					continue
				p = d[1].decode()
				if not os.path.exists(package + p):
					raise SystemExit(f"{f} names {p}, which is not in the package")
				out.append(p)
	return out


if __name__ == "__main__":
	a = argparse.ArgumentParser()
	a.add_argument("package")
	a.add_argument("what", choices=("boot", "systemserver", "single"))
	a.add_argument("--without", action="append", default=[])
	w = a.parse_args()
	file_name, which = {"boot": ("bootclasspath.pb", 1), "systemserver": ("systemserverclasspath.pb", 2),
		      "single": ("systemserverclasspath.pb", 4)}[w.what]
	print(":".join(paths(w.package, file_name, which, w.without)))
