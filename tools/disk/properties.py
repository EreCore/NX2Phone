#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Puts Android's system properties (getprop) into eight pieces of memory instead of almost four hundred.
Project maintainer: EreCore (Dean Schroeder)

  properties.py <package folder> <target folder, looks like the root of the device>

For each context in the lists *_property_contexts init creates a file of 128 KiB, and the same once more in
appcompat_override. On a phone only the pages that were written are really there. Here everything that is mapped has
to exist: 194 MiB for 23 KiB of text (run 0077), and each program opens more than forty of them when it starts. Which
context it is only decides who may read and set a property, and nobody checks that here (setenforce 0).
Names, types (bool, int ...) and exact/prefix stay as they are.
"""
import pathlib, sys, zlib

LISTINGS = ("system/etc/selinux/plat_property_contexts", "system_ext/etc/selinux/system_ext_property_contexts",
          "product/etc/selinux/product_property_contexts", "vendor/etc/selinux/vendor_property_contexts")
# All of them exist in the policy. Each piece has room for about 650 properties, the phone has 550.
CHUNKS = [f"u:object_r:{n}:s0" for n in ("default_prop", "system_prop", "build_prop", "debug_prop", "dalvik_config_prop",
                                           "boottime_prop", "init_service_status_prop", "exported_default_prop")]


def chunk(name):
	"""by the first two parts of the name: what belongs together stays together"""
	return CHUNKS[zlib.crc32(".".join(name.split(".")[:2]).encode()) % len(CHUNKS)]


package, dest = map(pathlib.Path, sys.argv[1:])
before, after, lines = set(), set(), 0
for listing in LISTINGS:
	source = dest / listing if (dest / listing).exists() else package / listing
	if not source.exists():
		continue
	fresh = []
	for z in source.read_text().split("\n"):
		w = z.split()
		if len(w) < 2 or w[0].startswith("#"):
			continue
		before.add(w[1])
		w[1] = CHUNKS[0] if w[0] == "*" else chunk(w[0])
		after.add(w[1])
		fresh.append(" ".join(w))
	lines += len(fresh)
	(dest / listing).parent.mkdir(parents=True, exist_ok=True)
	(dest / listing).write_text("\n".join(fresh) + "\n" if fresh else "")
if not lines or len(after) > len(CHUNKS):
	raise SystemExit("properties.py: no lists found")
print(f"Properties: {lines} rules, {len(before)} contexts in {len(after)} pieces")
