#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: GPL-2.0-or-later
"""Makes a shell of each module: name, signature and licenses, without the contents.
Project maintainer: EreCore (Dean Schroeder)

  module_shell.py <package folder> <folder with files of our own>

What is in a module lies on our disk, unpacked, in /apex, and nobody here mounts the image in it.
Android only reads the manifest from the file and whose it is, without checking the contents: it lies on the
system disk. The 39 files had 337 MB, among them a foreign kernel for virtual machines.
"""
import io
import pathlib
import struct
import sys
import zipfile

CONTENTS = {"apex_payload.img", "original_apex"}
TAG = b"APK Sig Block 42"


def signature_block(b, directory):
	"""the block with the signature, right before the directory of the ZIP file; empty if there is none"""
	if b[directory - 16:directory] != TAG:
		return b""
	n = struct.unpack_from("<Q", b, directory - 24)[0] + 8
	if n > directory or struct.unpack_from("<Q", b, directory - n)[0] + 8 != n:
		raise ValueError("the signature block is damaged")
	return b[directory - n:directory]


def directory_of(b):
	stop = b.rfind(b"PK\5\6")
	if stop < 0:
		raise ValueError("not a ZIP file")
	return stop, struct.unpack_from("<I", b, stop + 16)[0]


def aligned(name, spot):
	"""Fills up until the contents begin at a multiple of four: Android demands that for resources.arsc."""
	n = -(spot + 30 + len(name.encode()) + 6) % 4
	return struct.pack("<HHH", 0xd935, 2 + n, 4) + bytes(n)


def shell(b):
	_, directory = directory_of(b)
	block, out, empty = signature_block(b, directory), io.BytesIO(), 0
	with zipfile.ZipFile(io.BytesIO(b)) as from_, zipfile.ZipFile(out, "w") as to_:
		for i in from_.infolist():
			n = zipfile.ZipInfo(i.filename, i.date_time)
			n.compress_type, n.external_attr = i.compress_type, i.external_attr
			if i.filename in CONTENTS:
				empty, n.compress_type = empty + 1, zipfile.ZIP_STORED
			if n.compress_type == zipfile.ZIP_STORED:
				n.extra = aligned(n.filename, to_.fp.tell())
			to_.writestr(n, b"" if i.filename in CONTENTS else from_.read(i))
	if empty != 1:
		raise ValueError(f"{empty} images in it instead of one")
	c = bytearray(out.getvalue())
	stop, directory = directory_of(c)
	struct.pack_into("<I", c, stop + 16, directory + len(block))
	c = bytes(c[:directory]) + block + bytes(c[directory:])
	with zipfile.ZipFile(io.BytesIO(c)) as z:      # read once more, as Android does
		for i in z.infolist():
			begin = i.header_offset + 30 + sum(struct.unpack_from("<HH", c, i.header_offset + 26))
			if z.read(i) is None or (i.compress_type == zipfile.ZIP_STORED and begin % 4):
				raise ValueError(f"{i.filename} does not lie right")
	return c


def main():
	package, dest = map(pathlib.Path, sys.argv[1:3])
	before = after = n = 0
	# the two others in system_ext belong to devices for unlocking that do not exist here
	for p in [*sorted((package / "system/apex").glob("*.*apex")), package / "system_ext/apex/com.android.compos.apex"]:
		b = p.read_bytes()
		h = shell(b)
		(dest / p.relative_to(package)).parent.mkdir(parents=True, exist_ok=True)
		(dest / p.relative_to(package)).write_bytes(h)
		before, after, n = before + len(b), after + len(h), n + 1
	print(f"{n} modules without contents: {after / 1e6:.1f} instead of {before / 1e6:.0f} MB")


if __name__ == "__main__":
	main()
