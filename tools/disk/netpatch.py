#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: GPL-2.0-or-later
# Lets the network stack run inside the system server instead of in a program of its own (270 MiB, run 0054).
# Project maintainer: EreCore (Dean Schroeder)
#   netpatch.py <NetworkStack.apk | TetheringNext.apk> <target.apk> <SystemUI.apk>
#
# Android asks for this form first, for phones with little memory (ConnectivityModuleConnector): a service whose name
# ends in ".InProcess", in the process "system" and with its user. Only words of the manifest change. The user
# "android.uid.system" needs the certificate of the system, whose signature block comes from the third file: on the
# read-only disk only the certificate in it is looked at, the same as for SystemUI (systemui_tile.py).
import pathlib
import struct
import subprocess
import sys
import tempfile
import zipfile

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
from systemui_tile import ZIPALIGN, extract_sig_block, inject_sig_block  # noqa: E402

WORDS = {"android.uid.networkstack": "android.uid.system", "com.android.networkstack.process": "system",
         "android.net.INetworkStackConnector": "android.net.INetworkStackConnector.InProcess",
         "android.net.ITetheringConnector": "android.net.ITetheringConnector.InProcess"}
PERSISTENT = 0x0101000D           # the program "system" is there anyway


def length8(n):
	return bytes([n]) if n < 128 else bytes([0x80 | n >> 8, n & 255])


def read(b, p, utf8):
	if utf8:
		for _ in range(2):
			n = b[p]
			p += 1
			if n & 0x80:
				n = (n & 0x7F) << 8 | b[p]
				p += 1
		return b[p:p + n].decode("utf-8")
	n = struct.unpack_from("<H", b, p)[0]
	if n & 0x8000:
		raise SystemExit("a word in the manifest is too long")
	return b[p + 2:p + 2 + 2 * n].decode("utf-16-le")


def manifest(b):
	"""The words in the pool, in the same order: everything else points at them by their number."""
	which, head, n_bytes = struct.unpack_from("<HHI", b, 0)
	part, p_head, p_size, counts, styles, tags, offs, _ = struct.unpack_from("<HHIIIIII", b, head)
	if which != 3 or n_bytes != len(b) or part != 1 or styles:
		raise SystemExit("that is no manifest as we know it")
	utf8, places, data, done = bool(tags & 0x100), [], bytearray(), []
	for i in range(counts):
		w = read(b, head + offs + struct.unpack_from("<I", b, head + p_head + 4 * i)[0], utf8)
		if w in WORDS:
			done.append(w)
			w = WORDS[w]
		places.append(len(data))
		if utf8:
			data += length8(len(w)) + length8(len(w.encode())) + w.encode() + b"\0"
		else:
			data += struct.pack("<H", len(w)) + w.encode("utf-16-le") + b"\0\0"
	data += bytes(-len(data) % 4)
	new_start = p_head + 4 * counts
	pool = struct.pack("<HHIIIIII", 1, p_head, new_start + len(data), counts, 0, tags & ~1, new_start, 0) + \
		struct.pack(f"<{counts}I", *places) + bytes(data)
	rest = bytearray(b[head + p_size:])
	# the attribute "persistent" of the application: its number is in the table of attributes after the pool
	r_kind, r_head, r_size = struct.unpack_from("<HHI", rest, 0)
	if r_kind != 0x0180:
		raise SystemExit("the table of attributes is missing in the manifest")
	numbers = struct.unpack_from(f"<{(r_size - r_head) // 4}I", rest, r_head)
	i, n_set = r_size, 0
	while i < len(rest):
		s_kind, s_head, s_size = struct.unpack_from("<HHI", rest, i)
		if s_kind == 0x0102:
			_, _, astart, asize, acount = struct.unpack_from("<IIHHH", rest, i + s_head)
			for k in range(acount):
				a = i + s_head + astart + asize * k
				_, name, _, _, _, vtype, val = struct.unpack_from("<IIIHBBI", rest, a)
				if name < len(numbers) and numbers[name] == PERSISTENT and vtype == 0x12 and val:
					struct.pack_into("<I", rest, a + 16, 0)
					n_set += 1
		i += s_size
	fresh = bytearray(struct.pack("<HHI", which, head, 0) + b[8:head] + pool + rest)
	struct.pack_into("<I", fresh, 4, len(fresh))
	if len(done) != 3 or n_set != 1:
		raise SystemExit(f"the manifest does not say what is expected: {done}, {n_set} times persistent")
	return bytes(fresh)


def main():
	source, dest, chars = map(pathlib.Path, sys.argv[1:4])
	block = extract_sig_block(chars.read_bytes())
	if not block:
		raise SystemExit(f"{chars} has no block with a signature")
	with tempfile.TemporaryDirectory() as folder:
		raw, smooth = pathlib.Path(folder) / "a.apk", pathlib.Path(folder) / "b.apk"
		with zipfile.ZipFile(source) as z, zipfile.ZipFile(raw, "w") as n:
			for e in z.infolist():
				if e.filename.startswith("META-INF/") and e.filename.split(".")[-1] in ("SF", "RSA", "MF"):
					continue
				b = z.read(e)
				i = zipfile.ZipInfo(e.filename, date_time=e.date_time)
				i.compress_type, i.external_attr, i.create_system = e.compress_type, e.external_attr, e.create_system
				n.writestr(i, manifest(b) if e.filename == "AndroidManifest.xml" else b, compress_type=e.compress_type)
		subprocess.run([str(ZIPALIGN), "-f", "-p", "4", str(raw), str(smooth)], check=True)
		dest.write_bytes(inject_sig_block(smooth.read_bytes(), block))
	with zipfile.ZipFile(dest) as z:
		if z.testzip():
			raise SystemExit("the new package is not in order")
	print(f"{source.name}: runs in the system server")


if __name__ == "__main__":
	main()
