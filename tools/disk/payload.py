#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: GPL-2.0-or-later
# Reads payload.bin of an official package and writes the partitions we use as images,
# each checked against the SHA-256 in the manifest.
# Project maintainer: EreCore (Dean Schroeder)
#
#   payload.py list   <package.zip|payload.bin>
#   payload.py get    <package.zip|payload.bin> <target folder> [partition ...]   default: system system_ext product
#
# Format: system/update_engine, update_metadata.proto. "CrAU", version 2, manifest as protobuf,
# then the data of the operations. Only full packages (minor version 0): an operation of a
# delta package needs the old partition, which we do not have, and is refused.
import base64
import bz2
import hashlib
import lzma
import os
import struct
import sys
import time
import zipfile
from concurrent.futures import ProcessPoolExecutor, as_completed

# Everything else holds files of the manufacturer. We neither need nor want them.
ALLOWED = ("system", "system_ext", "product")
OPS = {0: "REPLACE", 1: "REPLACE_BZ", 2: "MOVE", 3: "BSDIFF", 4: "SOURCE_COPY", 5: "SOURCE_BSDIFF", 6: "ZERO", 7: "DISCARD",
       8: "REPLACE_XZ", 9: "PUFFDIFF", 10: "BROTLI_BSDIFF", 11: "ZUCCHINI", 12: "LZ4DIFF_BSDIFF", 13: "LZ4DIFF_PUFFDIFF",
       14: "REPLACE_ZSTD"}
MIB = 1 << 20


class Failure(Exception):
	pass


def varint(b, i):
	x = s = 0
	while True:
		if i >= len(b) or s > 63:
			raise Failure("protobuf: number cut off")
		c = b[i]
		i += 1
		x |= (c & 127) << s
		if c < 128:
			return x, i
		s += 7


def fields(b):
	"""Yields (field number, value) of one protobuf message; bytes for nested messages."""
	i = 0
	while i < len(b):
		k, i = varint(b, i)
		which = k & 7
		if which == 0:
			x, i = varint(b, i)
		elif which == 2:
			n, i = varint(b, i)
			if n > len(b) - i:
				raise Failure("protobuf: field is longer than the message")
			x = b[i:i + n]
			i += n
		elif which in (1, 5):
			n = 8 if which == 1 else 4
			if n > len(b) - i:
				raise Failure("protobuf: field cut off")
			x = int.from_bytes(b[i:i + n], "little")
			i += n
		else:
			raise Failure(f"protobuf: unknown kind of field {which}")
		yield k >> 3, x


def area(b):
	d = {1: 0, 2: 0}
	d.update(fields(b))
	return d[1], d[2]


class Payload:
	def __init__(self, where):
		"""path: payload.bin itself or the ZIP around it, where it lies uncompressed."""
		self.where = where
		self.props = {}
		with open(where, "rb") as f:
			head = f.read(4)
			f.seek(0, 2)
			stop = f.tell()
			self.base = 0
			self.length = stop
			if head == b"PK\x03\x04":
				self._from_zip(f)
			f.seek(self.base)
			magic, version, n_manifest, n_signature = struct.unpack(">4sQQI", f.read(24))
			if magic != b"CrAU" or version != 2:
				raise Failure(f"no payload.bin of version 2: {magic!r}, version {version}")
			if 24 + n_manifest + n_signature > self.length or n_manifest > 256 * MIB:
				raise Failure("the manifest is longer than the file")
			manifest = f.read(n_manifest)
			self.data = self.base + 24 + n_manifest + n_signature
			self.n_meta = 24 + n_manifest
			f.seek(self.base)
			self.meta_sha = hashlib.sha256(f.read(self.n_meta)).digest()
		self.block = 4096
		self.minor = 0
		self.partitions = {}
		self.state = None
		self.security_patch = None
		self.apex = []
		for k, x in fields(manifest):
			if k == 3:
				self.block = x
			elif k == 12:
				self.minor = x
			elif k == 13:
				p = self._partition(x)
				if p["name"] in self.partitions:
					raise Failure(f"partition is there twice: {p['name']}")
				self.partitions[p["name"]] = p
			elif k == 14:
				self.state = x
			elif k == 17:
				self.apex.append(dict(fields(x)))
			elif k == 18:
				self.security_patch = x.decode()
		if self.block != 4096:
			raise Failure(f"block size {self.block}")

	def _from_zip(self, f):
		with zipfile.ZipFile(f) as z:
			i = z.getinfo("payload.bin")
			if i.compress_type != zipfile.ZIP_STORED:
				raise Failure("payload.bin is compressed in the ZIP")
			f.seek(i.header_offset)
			h = struct.unpack("<IHHHHHIIIHH", f.read(30))
			if h[0] != 0x04034b50:
				raise Failure("no ZIP entry at the place of payload.bin")
			self.base = i.header_offset + 30 + h[9] + h[10]
			self.length = i.file_size
			for line in z.read("payload_properties.txt").decode().splitlines():
				k, _, v = line.partition("=")
				self.props[k] = v

	def _partition(self, b):
		p = {"name": None, "size": None, "sha256": None, "ops": [], "left_out": []}
		for k, x in fields(b):
			if k == 1:
				p["name"] = x.decode()
			elif k == 7:
				info = dict(fields(x))
				p["size"], p["sha256"] = info[1], info[2]
			elif k == 8:
				o = {"kind": None, "start": 0, "n": 0, "targets": [], "sha": None}
				for a, y in fields(x):
					if a == 1:
						o["kind"] = y
					elif a == 2:
						o["start"] = y
					elif a == 3:
						o["n"] = y
					elif a == 6:
						o["targets"].append(area(y))
					elif a == 8:
						o["sha"] = y
				p["ops"].append(o)
			elif k in (11, 15):
				# the device computes these itself, so the operations would not cover them
				p["left_out"].append((k, area(x)))
		if not p["name"] or p["size"] is None or len(p["sha256"] or b"") != 32:
			raise Failure("partition without a name, a size or a checksum")
		return p

	def check_whole(self):
		"""payload_properties.txt names size and SHA-256 of the whole file and of the manifest."""
		e = self.props
		if not e:
			return "no payload_properties.txt, only the checksums in the manifest"
		if int(e["FILE_SIZE"]) != self.length or int(e["METADATA_SIZE"]) != self.n_meta:
			raise Failure("the size does not fit payload_properties.txt")
		if base64.b64decode(e["METADATA_HASH"]) != self.meta_sha:
			raise Failure("the checksum of the manifest is wrong")
		if base64.b64decode(e["FILE_HASH"]) != sha_file(self.where, self.base, self.length):
			raise Failure("the checksum of payload.bin is wrong")
		return "size and SHA-256 of payload.bin and manifest match payload_properties.txt"


def sha_file(where, offs=0, n=None):
	h = hashlib.sha256()
	with open(where, "rb", buffering=0) as f:
		f.seek(offs)
		while n is None or n > 0:
			b = f.read(4 * MIB if n is None else min(n, 4 * MIB))
			if not b:
				if n:
					raise Failure(f"{where}: file is too short")
				break
			h.update(b)
			if n is not None:
				n -= len(b)
	return h.digest()


def _op(source, base, dest, nr, o, block, n_bytes):
	"""Runs one operation. Writes only inside the image, never beyond the size of the partition."""
	name = OPS.get(o["kind"], f"Art {o['kind']}")
	n_target = sum(z[1] for z in o["targets"]) * block
	if any((offs + n) * block > n_bytes for offs, n in o["targets"]):
		raise Failure(f"operation {nr}: target behind the end of the partition")
	if name in ("ZERO", "DISCARD"):
		return nr, name, n_target  # the image starts as a hole full of zeros
	if name not in ("REPLACE", "REPLACE_BZ", "REPLACE_XZ"):
		raise Failure(f"operation {nr}: {name} is not supported (not a full package?)")
	q = os.open(source, os.O_RDONLY)
	try:
		b = os.pread(q, o["n"], base + o["start"])
	finally:
		os.close(q)
	if len(b) != o["n"]:
		raise Failure(f"operation {nr}: data cut off")
	if not o["sha"] or hashlib.sha256(b).digest() != o["sha"]:
		raise Failure(f"operation {nr}: the checksum of the data is missing or wrong")
	if name == "REPLACE_BZ":
		b = bz2.decompress(b)
	elif name == "REPLACE_XZ":
		b = lzma.decompress(b)
	if len(b) != n_target:
		raise Failure(f"operation {nr}: {len(b)} instead of {n_target} bytes")
	z = os.open(dest, os.O_WRONLY)
	try:
		offs = 0
		for start, n in o["targets"]:
			n *= block
			if os.pwrite(z, memoryview(b)[offs:offs + n], start * block) != n:
				raise Failure(f"operation {nr}: writing was cut off")
			offs += n
	finally:
		os.close(z)
	return nr, name, n_target


def coverage(p, block):
	"""Every block of the partition must be written exactly once, or the image has a hole nobody noticed."""
	state = 0
	for offs, n in sorted(z for o in p["ops"] for z in o["targets"]):
		if offs != state:
			raise Failure(f"{p['name']}: Block {min(offs, state)} {'duplicate' if offs < state else 'missing'}")
		state += n
	if state * block != p["size"]:
		raise Failure(f"{p['name']}: the operations cover {state * block} of {p['size']} bytes")


def get(pl, folder, names, jobs):
	os.makedirs(folder, exist_ok=True)
	if pl.minor:
		raise Failure("a package of differences, it needs the old partition")
	for n in names:
		if n not in ALLOWED:
			raise Failure(f"{n}: is not unpacked, allowed are {', '.join(ALLOWED)}")
		if n not in pl.partitions:
			raise Failure(f"{n}: not in the package")
	with ProcessPoolExecutor(jobs) as pool:
		for name in names:
			p = pl.partitions[name]
			dest = os.path.join(folder, name + ".img")
			if os.path.exists(dest) and os.path.getsize(dest) == p["size"] and sha_file(dest) == p["sha256"]:
				print(f"{name:11s} is there already, SHA-256 is right")
				continue
			t = time.monotonic()
			if p["left_out"]:
				raise Failure(f"{name}: hash tree or FEC are not in the package")
			coverage(p, pl.block)
			fresh = dest + ".new"
			with open(fresh, "wb") as f:
				f.truncate(p["size"])
			kinds = {}
			orders = [pool.submit(_op, pl.where, pl.data, fresh, i, o, pl.block, p["size"]) for i, o in enumerate(p["ops"])]
			for a in as_completed(orders):
				_, which, n = a.result()
				kinds[which] = kinds.get(which, 0) + 1
			actual = sha_file(fresh)
			if actual != p["sha256"]:
				raise Failure(f"{name}: SHA-256 {actual.hex()} instead of {p['sha256'].hex()}, see {fresh}")
			os.rename(fresh, dest)
			print(f"{name:11s} {p['size']:11d} bytes  SHA-256 {actual.hex()} is right  "
			      f"{' '.join(f'{k}={v}' for k, v in sorted(kinds.items()))}  {time.monotonic() - t:.1f} s", flush=True)


def main(a):
	if len(a) < 2 or a[0] not in ("list", "get"):
		print(__doc__ or "payload.py list|get <package.zip> [target folder] [partition ...]", file=sys.stderr)
		return 2
	pl = Payload(a[1])
	print(pl.check_whole())
	print(f"State {time.strftime('%Y-%m-%d %H:%M:%S', time.gmtime(pl.state or 0))} UTC, security patch {pl.security_patch}, "
	      f"{len(pl.partitions)} partitions, {len(pl.apex)} APEX entries")
	if a[0] == "list":
		for n, p in sorted(pl.partitions.items()):
			print(f"{n:20s} {p['size']:11d} {len(p['ops']):5d} operations  {p['sha256'].hex()}"
			      f"{'' if n in ALLOWED else '  (is not unpacked)'}")
		return 0
	if len(a) < 3:
		raise Failure("the target folder is missing")
	get(pl, a[2], a[3:] or list(ALLOWED), int(os.environ.get("JOBS", "8")))
	return 0


if __name__ == "__main__":
	try:
		sys.exit(main(sys.argv[1:]))
	except (Failure, OSError, lzma.LZMAError, KeyError, ValueError) as e:
		print(f"ERROR: {type(e).__name__}: {e}", file=sys.stderr)
		sys.exit(1)
