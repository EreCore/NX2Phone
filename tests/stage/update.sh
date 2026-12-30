#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# An update with two small disks: broken off, repeated, for a wrong disk, and the result bit by bit.
# Project maintainer: EreCore (Dean Schroeder)
#   update.sh <test_update> <source folder> <work folder> [Emulator]
set -euo pipefail
p=$1; q=$2; w=$3; shift 3
rm -rf "$w"; mkdir -p "$w"/{old,new,wrong}
python3 - "$w" "$q" <<'PY'
import pathlib, random, struct, sys, zlib
w = pathlib.Path(sys.argv[1]); sys.path.insert(0, sys.argv[2] + "/tools/disk")
from startpack import ENTRY, HEAD, CHUNK, SUPER, Disk, pack
z = random.Random(7)
old = [z.randbytes(CHUNK // 2) + bytes(CHUNK // 2) for _ in range(40)]
fresh = [s if i % 3 else z.randbytes(CHUNK // 4) + bytes(3 * CHUNK // 4) for i, s in enumerate(old)] + [z.randbytes(CHUNK) for _ in range(5)]
def folder(name, chunks, sequences):
	o = w / name
	(o / "root.000").write_bytes(b"".join(chunks))
	for file_name, nr in sequences.items():
		s = [pack(chunks[i]) for i in nr]
		t = b"".join(ENTRY.pack(i, len(x), zlib.crc32(x)) for i, x in zip(nr, s))
		(o / file_name).write_bytes(HEAD.pack(b"NX2PACK1", len(nr), CHUNK, max(map(len, s)), zlib.crc32(t), chunks[0][SUPER:2 * SUPER]) + t + b"".join(s))
	(o / "start.ani").write_bytes(z.randbytes(5000))
folder("old", old, {"start.pak": [5, 1, 0, 9, 30], "apps.pak": [2, 7, 8]})
folder("new", fresh, {"start.pak": [1, 5, 0, 44, 10, 9, 31], "apps.pak": [8, 7, 3, 2, 30]})
folder("wrong", [z.randbytes(CHUNK) for _ in range(40)], {})
PY
echo old > "$w/m-old"; echo new > "$w/m-new"
"$q/tools/release/update.py" "$w/old" "$w/new" "$w/upd" "NX2Phone-Dev=$w/m-new" "NX2Phone=$w/m-new"
card() { rm -rf "$w/sd"; mkdir -p "$w/sd/NX2Phone-Dev/disk" "$w/sd/NX2Phone/disk"; cp "$w/old/"* "$w/sd/NX2Phone-Dev/disk/"; cp "$w/$1/"* "$w/sd/NX2Phone/disk/"
	for e in NX2Phone-Dev NX2Phone; do cp "$w/m-old" "$w/sd/$e/manifest.sha256"; echo data > "$w/sd/$e/disk/data.000"; done; cp -r "$w/upd" "$w/sd/NX2Phone-Dev/update"; }
actual() { for f in "$w/$2/"*; do cmp "$f" "$w/sd/$1/disk/${f##*/}"; done; cmp "$w/m-$3" "$w/sd/$1/manifest.sha256"; grep -qx data "$w/sd/$1/disk/data.000"; ! ls "$w/sd/$1/disk" | grep -q 'new$'; }
echo "== in one go"; card old; "$@" "$p" "$w/sd/NX2Phone-Dev"; actual NX2Phone-Dev new new; actual NX2Phone new new; [ ! -e "$w/sd/NX2Phone-Dev/update" ]
echo "== once more: nothing to do"; "$@" "$p" "$w/sd/NX2Phone-Dev"; actual NX2Phone-Dev new new
echo "== a piece is missing: do not start, and after that it works"; card old; mv "$w/sd/NX2Phone-Dev/update/root-00.pak" "$w/away"
! "$@" "$p" "$w/sd/NX2Phone-Dev"; mv "$w/away" "$w/sd/NX2Phone-Dev/update/root-00.pak"; "$@" "$p" "$w/sd/NX2Phone-Dev"; actual NX2Phone-Dev new new; actual NX2Phone new new
echo "== a piece is damaged"; card old; printf 'X' | dd of="$w/sd/NX2Phone-Dev/update/root-00.pak" bs=1 seek=200000 conv=notrunc status=none; ! "$@" "$p" "$w/sd/NX2Phone-Dev"
echo "== the release version has another disk: it stays as it is"; card wrong; "$@" "$p" "$w/sd/NX2Phone-Dev"; actual NX2Phone-Dev new new; actual NX2Phone wrong old
echo "== without the old packages: the disk is right all the same"; card old; rm "$w/sd/NX2Phone-Dev/disk/"*.pak; "$@" "$p" "$w/sd/NX2Phone-Dev"; cmp "$w/new/root.000" "$w/sd/NX2Phone-Dev/disk/root.000"
echo "everything is right"; rm -rf "$w"
