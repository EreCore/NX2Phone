#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""What has changed on the phone's disk, so that it can go over the connection to the PC (stage/update.h).
Project maintainer: EreCore (Dean Schroeder)

  update.py <old folder with root.*> <new folder with root.*> <target folder> [NX2Phone-Dev=<manifest.sha256> ...]

On the console the Dev version puts everything in at its next start, also into the release version beside it.
nx2phone.py update <package> calls this and sends the result there.
"""
import concurrent.futures, hashlib, os, pathlib, shutil, struct, sys, zlib

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / "disk"))
from startpack import ENTRY, HEAD, CHUNK, SUPER, Disk, pack  # noqa: E402

PER_PACKAGE = 256                  # pieces: at most 64 MiB to transfer in one go
REST, OLD, NEW = 0, {"start.pak": 1, "apps.pak": 2}, 16


def entries(where):
	"""(begin, length) of all chunks of a pack, and how long its head with the table is"""
	with open(where, "rb") as f:
		head = HEAD.unpack(f.read(HEAD.size))
		if head[0] != b"NX2PACK1":
			raise SystemExit(f"{where} is not a pack")
		offs, chunks = HEAD.size + head[1] * ENTRY.size, []
		head_part = offs
		for _, length, _ in ENTRY.iter_unpack(f.read(head[1] * ENTRY.size)):
			chunks.append((offs, length))
			offs += length
	return chunks, head_part


def contents(where):
	b = where.read_bytes()
	chunks, head_part = entries(where)
	return b, head_part, [(hashlib.blake2b(b[offs:offs + n], digest_size=20).digest(), offs, n) for offs, n in chunks]


def build(old, fresh, dest, manifests):
	old, fresh, dest = map(pathlib.Path, (old, fresh, dest))
	a, n = Disk(old), Disk(fresh)
	if n.n_bytes % CHUNK or (len(n.parts) > 1 and n.part != 1 << 30):
		raise SystemExit("the new disk has another shape than expected")
	exists = a.n_bytes // CHUNK
	with concurrent.futures.ThreadPoolExecutor(os.cpu_count()) as threads:
		different = list(threads.map(lambda i: i >= exists or a.chunk(i) != n.chunk(i), range(n.n_bytes // CHUNK)))
		numbers = [i for i, x in enumerate(different) if x and i] + [0]        # the one with the name of the disk last
		if a.chunk(0)[SUPER:2 * SUPER] == n.chunk(0)[SUPER:2 * SUPER]:
			raise SystemExit("nothing has changed on the disk")
		if dest.exists():
			shutil.rmtree(dest)
		dest.mkdir(parents=True)
		new_super, source, packages = n.chunk(0)[SUPER:2 * SUPER], {}, 0
		for offs in range(0, len(numbers), PER_PACKAGE):
			nr = numbers[offs:offs + PER_PACKAGE]
			chunks = list(threads.map(lambda i: pack(n.chunk(i)), nr))
			table = b"".join(ENTRY.pack(i, len(s), zlib.crc32(s)) for i, s in zip(nr, chunks))
			(dest / f"root-{packages:02d}.pak").write_bytes(
				HEAD.pack(b"NX2PACK1", len(nr), CHUNK, max(map(len, chunks)), zlib.crc32(table), new_super) + table + b"".join(chunks))
			place = HEAD.size + len(table)
			for s in chunks:
				source[hashlib.blake2b(s, digest_size=20).digest()] = (NEW + packages, place)
				place += len(s)
			packages += 1
	if packages > 99:
		raise SystemExit("too much for an update, please install the whole package")
	for name, from_ in OLD.items():                # the card has it already: that is the shortest way
		if (old / name).exists():
			for h, place, _ in contents(old / name)[2]:
				source.setdefault(h, (from_, place))
	rest = bytearray()
	for name in OLD:
		if not (fresh / name).exists():
			continue
		b, head_part, chunks = contents(fresh / name)
		steps = [[REST, head_part, len(rest)]]
		rest += b[:head_part]
		for h, place, length in chunks:
			if h not in source:
				source[h] = (REST, len(rest))
				rest += b[place:place + length]
			from_, location = source[h]
			last = steps[-1]
			if last[0] == from_ and last[2] + last[1] == location and last[1] + length < 1 << 30:
				last[1] += length
			else:
				steps.append([from_, length, location])
		(dest / f"{name}.rez").write_bytes(struct.pack("<8sQII", b"NX2REZ01", len(b), zlib.crc32(b), len(steps)) +
		                                   b"".join(struct.pack("<IIQ", *s) for s in steps))
	(dest / "rest").write_bytes(rest)
	(dest / "super").write_bytes(a.chunk(0)[SUPER:2 * SUPER] + new_super)
	if (fresh / "start.ani").exists() and (not (old / "start.ani").exists() or (old / "start.ani").read_bytes() != (fresh / "start.ani").read_bytes()):
		shutil.copyfile(fresh / "start.ani", dest / "start.ani")
	for version, manifest in manifests.items():
		shutil.copyfile(manifest, dest / f"{version}.manifest")
	(dest / "id").write_text(hashlib.sha256(b"".join(hashlib.sha256(p.read_bytes()).digest() for p in sorted(dest.iterdir()))).hexdigest() + "\n")
	(dest / "ready").write_text(f"NX2UPDATE1 {n.n_bytes} {packages} {len(numbers)}\n")
	return len(numbers), sum(p.stat().st_size for p in dest.iterdir())


if __name__ == "__main__":
	if len(sys.argv) < 4:
		raise SystemExit(__doc__)
	chunks, bytes_ = build(*sys.argv[1:4], dict(x.split("=", 1) for x in sys.argv[4:]))
	print(f"{sys.argv[3]}: {chunks * CHUNK >> 20} MiB of the disk are new, to transfer {bytes_ / 1048576:.0f} MiB")
