#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: GPL-2.0-or-later
# Unpacks the images of the official package with everything a normal user can store, and writes
# everything else (owners, exact modes, SELinux labels, capabilities) into tables.
# Project maintainer: EreCore (Dean Schroeder)
#
#   unpack.py <package folder> system|system_ext|product ...    from images/<name>.img
#   unpack.py <package folder> apex [name ...]                  from system/apex and system_ext/apex
#   unpack.py <package folder> table                            joins attribute/*.tsv into attribute.tsv
#
# Layout: the paths of the device lie directly under the package folder (/system/bin/sh ->
# system/bin/sh, /apex/<name>/... -> apex/<name>/...). What else lies in the root of the system
# image goes to root/.
import csv
import hashlib
import os
import shutil
import sys
import time
from concurrent.futures import ProcessPoolExecutor

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import apexfile  # noqa: E402
import filesystem  # noqa: E402

Failure = filesystem.Failure
COLUMNS = ("file", "image", "path", "kind", "rights", "uid", "gid", "size", "mtime", "inode", "links", "selinux",
           "capability", "xattr", "target", "sha256")


def text(b):
	"""Bytes as text for the tables: printable ASCII stays, the rest becomes \\xNN. Reversible, see raw()."""
	return "".join(chr(c) if 32 <= c < 127 and c != 92 else f"\\x{c:02x}" for c in b)


def raw(t):
	"""The bytes that text() was given."""
	return t.encode("ascii").decode("unicode_escape").encode("latin-1") if "\\" in t else t.encode("ascii")


def line(file_name, image, where, k, dest, sha):
	"""One row of the table; every attribute of the inode appears, none is dropped."""
	x = dict(k.xattrs)
	# mkfs.erofs stores labels without the zero at the end, ext4 tools with it; the kernel takes both
	label = x.pop("security.selinux", b"").removesuffix(b"\0")
	if b"\0" in label:
		raise Failure(f"{where!r}: SELinux-Label mit Nullbyte")
	cap = x.pop("security.capability", b"")
	return (text(file_name), image, text(where), k.which, f"{k.rights:04o}", k.uid, k.gid, k.n_bytes,
	        f"{k.mtime}.{k.mtime_ns:09d}" if k.mtime_ns else k.mtime, k.nr, k.nlink, text(label), cap.hex(),
	        ",".join(f"{n}={v.hex()}" for n, v in sorted(x.items())), dest, sha)


def place(image, where):
	"""Where a path of an image belongs: (path on this PC below the package folder, path on the device)."""
	if image == "system":
		if where == b"/system" or where.startswith(b"/system/"):
			return where[1:], where
		return b"root" + (b"" if where == b"/" else where), where
	head_part = b"/apex/" + image[5:].encode() if image.startswith("apex:") else b"/" + image.encode()
	device = head_part if where == b"/" else head_part + where
	return device[1:], device


def write_file(fs, k, catalog, name):
	"""Writes one regular file with its holes and returns the SHA-256 of the contents."""
	h = hashlib.sha256()
	fd = os.open(name, os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW, 0o600, dir_fd=catalog)
	try:
		state = 0
		for offs, d in fs.chunks(k):
			if offs < state or offs + len(d) > k.n_bytes:
				raise Failure(f"inode {k.nr}: chunks in the wrong order")
			while state < offs:
				n = min(offs - state, len(filesystem.ZEROS))
				h.update(filesystem.ZEROS[:n])
				state += n
			h.update(d)
			o = 0
			while o < len(d):
				n = os.pwrite(fd, d[o:o + (16 << 20)], offs + o)
				if n <= 0:
					raise Failure("writing makes no progress")
				o += n
			state = offs + len(d)
		while state < k.n_bytes:
			n = min(k.n_bytes - state, len(filesystem.ZEROS))
			h.update(filesystem.ZEROS[:n])
			state += n
		os.ftruncate(fd, k.n_bytes)
		# readable for us, never setuid on this PC; the exact mode is in the table
		os.fchmod(fd, k.rights & 0o777 | 0o400)
		os.utime(fd, ns=(k.mtime * 10**9 + k.mtime_ns,) * 2)
	finally:
		os.close(fd)
	return h.hexdigest()


def extract(fs, image, package):
	"""Unpacks one file system below the package and writes attribute/<image>.tsv. Returns numbers for the summary."""
	t0 = time.monotonic()
	top = {}      # PC path of a folder -> open descriptor; a name is only ever created, never opened through a link
	first = {}     # inode with several names -> first path
	folder = []
	lines = []
	counts = {}
	total = 0
	fresh = {}

	def begin(file_name):
		"""A tree is built next to its place and moved there when it is complete."""
		o, _, name = file_name.rpartition(b"/")
		z = os.path.join(package, os.fsdecode(o)) if o else package
		os.makedirs(z, exist_ok=True)
		finished = os.path.join(z, os.fsdecode(name))
		tmp = os.path.join(z, "." + os.fsdecode(name) + ".new")
		if os.path.lexists(tmp):
			shutil.rmtree(tmp)
		os.mkdir(tmp, 0o700)
		fresh[tmp] = finished
		return os.open(tmp, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW)

	try:
		for where, k in filesystem.walk_tree(fs):
			file_name, device = place(image, where)
			counts[k.which] = counts.get(k.which, 0) + 1
			dest = sha = ""
			o, _, name = file_name.rpartition(b"/")
			if o not in top:
				if k.which != "d":
					raise Failure(f"{where!r}: the folder above it is missing")
				top[file_name] = begin(file_name)
				folder.append((file_name, k))
			elif k.which == "d":
				os.mkdir(name, 0o700, dir_fd=top[o])
				top[file_name] = os.open(name, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW, dir_fd=top[o])
				folder.append((file_name, k))
			elif k.which == "l":
				b = fs.contents(k)
				if not b or b"\0" in b:
					raise Failure(f"{where!r}: link without a target")
				dest = text(b)
				os.symlink(b, name, dir_fd=top[o])
			elif k.which == "f":
				if k.nr in first:
					a_o, a_name, sha = first[k.nr]
					os.link(a_name, name, src_dir_fd=top[a_o], dst_dir_fd=top[o], follow_symlinks=False)
				else:
					sha = write_file(fs, k, top[o], name)
					total += k.n_bytes
					if k.nlink > 1:
						first[k.nr] = (o, name, sha)
			else:
				# devices need root; they are in the table and nowhere else
				dest = "%d:%d" % k.rdev if k.rdev else ""
			lines.append(line(file_name, image, device, k, dest, sha))
		for file_name, k in reversed(folder):
			fd = top[file_name]
			os.fchmod(fd, k.rights & 0o777 | 0o700)
			os.utime(fd, ns=(k.mtime * 10**9 + k.mtime_ns,) * 2)
	finally:
		for fd in top.values():
			os.close(fd)
	for tmp, finished in fresh.items():
		if os.path.lexists(finished):
			shutil.rmtree(finished)
		os.rename(tmp, finished)
	os.makedirs(os.path.join(package, "attribute"), exist_ok=True)
	write_table(os.path.join(package, "attribute", image.replace(":", "-") + ".tsv"), COLUMNS, lines)
	return image, fs.name, counts, total, time.monotonic() - t0


def write_table(where, columns, lines):
	fresh = where + ".new"
	with open(fresh, "w", encoding="utf-8", newline="") as f:
		w = csv.writer(f, delimiter="\t", lineterminator="\n", quoting=csv.QUOTE_NONE, quotechar=None)
		w.writerow(columns)
		w.writerows(lines)
	os.rename(fresh, where)


def read_table(where):
	with open(where, encoding="utf-8", newline="") as f:
		return list(csv.DictReader(f, delimiter="\t", quoting=csv.QUOTE_NONE))


def one_image(package, name):
	with filesystem.open_it(os.path.join(package, "images", name + ".img")) as fs:
		return extract(fs, name, package)


def one_apex(package, where):
	"""Takes the payload out of one module, checks it against its signed hash tree and unpacks it."""
	a = apexfile.Apex(where)
	dest = os.path.join(package, "images", "apex", a.name + ".img")
	os.makedirs(os.path.dirname(dest), exist_ok=True)
	with open(dest + ".new", "wb") as f:
		f.write(a.payload)
	os.rename(dest + ".new", dest)
	with filesystem.open_it(dest) as fs:
		inside = fs.contents(next(k for p, k in filesystem.walk_tree(fs) if p == b"/apex_manifest.pb"))
		if inside != a.manifest_raw:
			raise Failure(f"{where}: the manifests inside and outside differ")
		result = extract(fs, "apex:" + a.name, package)
	return result, a.line("/" + os.path.relpath(where, package), fs.features)


def module(package, names):
	everything = []
	for o in ("system/apex", "system_ext/apex", "product/apex"):
		v = os.path.join(package, o)
		if os.path.isdir(v):
			everything += [os.path.join(v, n) for n in sorted(os.listdir(v)) if n.endswith((".apex", ".capex"))]
	if names:
		everything = [p for p in everything if os.path.basename(p).rsplit(".", 1)[0] in names]
		if len(everything) != len(names):
			raise Failure("not every module that was named was found")
	return everything


def table(package):
	"""Joins the tables of all images, partitions first."""
	v = os.path.join(package, "attribute")
	names = sorted((n for n in os.listdir(v) if n.endswith(".tsv")), key=lambda n: (n.startswith("apex-"), n))
	lines = []
	for n in names:
		lines += [tuple(z[s] for s in COLUMNS) for z in read_table(os.path.join(v, n))]
	write_table(os.path.join(package, "attribute.tsv"), COLUMNS, lines)
	print(f"attribute.tsv: {len(lines)} lines from {len(names)} images")


def say(result):
	image, which, counts, total, t = result
	print(f"{image:55s} {which:5s} {counts.get('f', 0):5d} files {counts.get('d', 0):4d} folders {counts.get('l', 0):4d} links "
	      f"{sum(n for a, n in counts.items() if a not in 'fdl'):2d} others {total / (1 << 20):8.1f} MiB {t:5.1f} s", flush=True)


def main(a):
	if len(a) < 2:
		print("unpack.py <package folder> system|system_ext|product ... | apex [name ...] | table", file=sys.stderr)
		return 2
	package = os.path.abspath(a[0])
	jobs = int(os.environ.get("JOBS", "8"))
	if a[1] == "table":
		table(package)
		return 0
	with ProcessPoolExecutor(jobs) as pool:
		if a[1] == "apex":
			lines = []
			for f in [pool.submit(one_apex, package, p) for p in module(package, a[2:])]:
				result, z = f.result()
				say(result)
				lines.append(z)
			if not a[2:]:
				write_table(os.path.join(package, "apex.tsv"), apexfile.COLUMNS, lines)
		else:
			for f in [pool.submit(one_image, package, n) for n in a[1:]]:
				say(f.result())
	return 0


if __name__ == "__main__":
	try:
		sys.exit(main(sys.argv[1:]))
	except (Failure, apexfile.Failure, OSError) as e:
		print(f"ERROR: {type(e).__name__}: {e}", file=sys.stderr)
		sys.exit(1)
