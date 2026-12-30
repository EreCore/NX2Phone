#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Packs what the start reads from the system disk, one after the other, into one file (kernel/pack.h).
Project maintainer: EreCore (Dean Schroeder)

  startpack.py <folder with root.*> <order> [name]     writes start.pak beside it and reads it back to check it

The simulator writes down the order (NX2SIM_BLK_RECORD, see first_start.sh): numbers of chunks of 256 KiB,
4 bytes each, in the order in which they are needed for the first time.
"""
import concurrent.futures, ctypes, ctypes.util, os, pathlib, struct, sys, zlib

CHUNK, SUPER = 256 << 10, 1024
HEAD, ENTRY = struct.Struct("<8sIIII1024s"), struct.Struct("<III")
lz4 = ctypes.CDLL(ctypes.util.find_library("lz4") or "liblz4.so.1")


def pack(raw):
	"""A chunk as an LZ4 block. What does not get smaller by that stays as it is."""
	dest = ctypes.create_string_buffer(CHUNK)
	n = lz4.LZ4_compress_HC(raw, dest, len(raw), CHUNK - 1, 12)
	return dest.raw[:n] if n > 0 else raw


def unpack(b):
	if len(b) == CHUNK:
		return b
	dest = ctypes.create_string_buffer(CHUNK)
	if lz4.LZ4_decompress_safe(b, dest, len(b), CHUNK) != CHUNK:
		raise SystemExit("a chunk cannot be unpacked")
	return dest.raw


class Disk:
	"""root.000, root.001 ... as one disk"""
	def __init__(self, folder):
		self.parts = [open(p, "rb") for p in sorted(folder.glob("root.[0-9][0-9][0-9]"))]
		if not self.parts:
			raise SystemExit(f"{folder}: no root.*")
		self.part = os.fstat(self.parts[0].fileno()).st_size
		self.n_bytes = sum(os.fstat(t.fileno()).st_size for t in self.parts)

	def chunk(self, nr):
		offs, b = nr * CHUNK, b""
		while len(b) < CHUNK and offs + len(b) < self.n_bytes:
			t, o = divmod(offs + len(b), self.part)
			d = os.pread(self.parts[t].fileno(), min(CHUNK - len(b), self.part - o), o)
			if not d:
				raise SystemExit("the disk is shorter than thought")
			b += d
		return b.ljust(CHUNK, b"\0")


def main():
	if len(sys.argv) not in (3, 4):
		raise SystemExit(__doc__)
	folder = pathlib.Path(sys.argv[1])
	disk = Disk(folder)
	b = pathlib.Path(sys.argv[2]).read_bytes()
	numbers = list(dict.fromkeys(struct.unpack(f"<{len(b) // 4}I", b)))
	if not numbers or max(numbers) * CHUNK >= disk.n_bytes:
		raise SystemExit("the order does not fit the disk")
	with concurrent.futures.ThreadPoolExecutor(os.cpu_count()) as threads:   # ctypes gives Python's lock back meanwhile
		chunks = list(threads.map(lambda nr: pack(disk.chunk(nr)), numbers))
	table = b"".join(ENTRY.pack(nr, len(s), zlib.crc32(s)) for nr, s in zip(numbers, chunks))
	head = HEAD.pack(b"NX2PACK1", len(numbers), CHUNK, max(map(len, chunks)), zlib.crc32(table), disk.chunk(0)[SUPER:2 * SUPER])
	name = sys.argv[3] if len(sys.argv) == 4 else "start.pak"      # apps.pak: what each app reads
	dest, fresh = folder / name, folder / (name + ".new")
	with open(fresh, "wb") as f:
		f.write(head + table)
		for s in chunks:
			f.write(s)
	del chunks
	with open(fresh, "rb") as f:   # and once more from the start, against the disk
		f.seek(len(head) + len(table))
		for nr, length, check in ENTRY.iter_unpack(table):
			s = f.read(length)
			if zlib.crc32(s) != check or unpack(s) != disk.chunk(nr):
				raise SystemExit(f"chunk {nr} is not right after it was written")
	fresh.replace(dest)
	print(f"{dest}: {len(numbers)} chunks, {len(numbers) * CHUNK >> 20} MiB in {dest.stat().st_size / 1048576:.0f} MiB")


if __name__ == "__main__":
	main()
