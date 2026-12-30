#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: GPL-2.0-or-later
# Checks the unpacked package: images against the manifest, files against the table, and
# everything against a second reader that is not ours (debugfs of e2fsprogs).
# Project maintainer: EreCore (Dean Schroeder)
#
#   check.py part1      <package folder>    partitions against the manifest, tree against attribute.tsv, modules complete
#   check.py crosscheck <package folder>    each file and each attribute of the ext4 images against debugfs
#
# Nothing is changed. Every difference is one line, the number of differences decides the exit code.
import hashlib
import os
import re
import shutil
import stat
import subprocess
import sys
import tempfile
from concurrent.futures import ProcessPoolExecutor

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import apexfile  # noqa: E402
import unpack  # noqa: E402
import filesystem  # noqa: E402
import payload  # noqa: E402

raw, text = unpack.raw, unpack.text


def sha(where):
	with open(where, "rb") as f:
		return hashlib.file_digest(f, "sha256").hexdigest()


def _file(order):
	"""Compares one row of the table with the file on this PC. Returns what differs, or None."""
	package, z = order
	p = os.path.join(os.fsencode(package), raw(z["file"]))
	try:
		st = os.lstat(p)
		which = {stat.S_IFREG: "f", stat.S_IFDIR: "d", stat.S_IFLNK: "l"}.get(stat.S_IFMT(st.st_mode), "?")
		if which != z["kind"]:
			return None if z["kind"] in "cbps" else f"{z['file']}: kind {which} instead of {z['kind']}"
		if which == "l":
			return None if os.readlink(p) == raw(z["target"]) else f"{z['file']}: another link target"
		expected = int(z["rights"], 8) & 0o777 | (0o700 if which == "d" else 0o400)
		if stat.S_IMODE(st.st_mode) != expected:
			return f"{z['file']}: rights {stat.S_IMODE(st.st_mode):o} instead of {expected:o}"
		if which == "f":
			if st.st_size != int(z["size"]):
				return f"{z['file']}: {st.st_size} instead of {z['size']} bytes"
			if sha(p) != z["sha256"]:
				return f"{z['file']}: SHA-256 is wrong"
	except FileNotFoundError:
		return None if z["kind"] in "cbps" else f"{z['file']}: is missing"
	return None


def tree(package, pool):
	"""Table against the folders, both ways: nothing missing, nothing changed, nothing extra."""
	lines = unpack.read_table(os.path.join(package, "attribute.tsv"))
	errors = [f for f in pool.map(_file, ((package, z) for z in lines), chunksize=64) if f]
	expected = {raw(z["file"]) for z in lines}
	if len(expected) != len(lines):
		errors.append("attribute.tsv: a path is there twice")
	top = sorted({d.split(b"/")[0] for d in expected})
	root = os.fsencode(package)
	for o in top:
		for v, folder, files in os.walk(os.path.join(root, o)):
			for n in folder + files:
				p = os.path.relpath(os.path.join(v, n), root)
				if p not in expected and p.count(b"/") + (o == b"apex") > (1 if o == b"apex" else 0) and not (o == b"apex" and p.count(b"/") < 1):
					errors.append(f"{text(p)}: is not in the table")
	print(f"Tree: {len(lines)} entries against attribute.tsv, {sum(int(z['size']) for z in lines if z['kind'] == 'f') >> 20} MiB, "
	      f"{len(errors)} differences")
	return errors


def part1(package, pool):
	errors = []
	zips = [n for n in os.listdir(package) if n.endswith(".zip")]
	if len(zips) != 1:
		return [f"{len(zips)} ZIP files in the package folder"]
	pl = payload.Payload(os.path.join(package, zips[0]))
	print(pl.check_whole())
	pictures = {n: os.path.join(package, "images", n + ".img") for n in payload.ALLOWED}
	for (n, p), actual in zip(pictures.items(), pool.map(sha, pictures.values())):
		good = actual == pl.partitions[n]["sha256"].hex() and os.path.getsize(p) == pl.partitions[n]["size"]
		print(f"{n:11s} {os.path.getsize(p):11d} bytes  SHA-256 {actual} {'matches the manifest' if good else 'WRONG'}")
		if not good:
			errors.append(f"{n}: the partition differs from the manifest")
	leftovers = [os.path.join(v, n) for v, o, d in os.walk(package) for n in o + d if n.endswith(".new")]
	errors += [f"{r}: left over from a run that was broken off" for r in leftovers]
	# every module of the partitions, and every module the manifest names for them
	module = unpack.module(package, [])
	listing = {z["name"]: z for z in unpack.read_table(os.path.join(package, "apex.tsv"))}
	result = list(pool.map(_module, ((package, p) for p in module)))
	for name, f in result:
		errors += f
		if name not in listing:
			errors.append(f"{name}: is missing in apex.tsv")
	da = {n for n, _ in result}
	manifest = {bytes(a[1]).decode() for a in pl.apex}
	foreign = sorted(manifest - da)
	if da - manifest or len(da) != len(listing):
		errors.append(f"Modules without an entry in the manifest: {sorted(da - manifest)}")
	folder = set(os.listdir(os.path.join(package, "apex")))
	if folder != da:
		errors.append(f"apex/: {sorted(folder ^ da)} does not fit the modules")
	print(f"Modules: {len(da)} of {len(manifest)} in the manifest, signature and hash tree checked for each, {len(leftovers)} half files")
	print(f"Not unpacked, because they are in vendor: {', '.join(foreign) or 'none'}")
	return errors + tree(package, pool)


def _module(order):
	package, p = order
	try:
		a = apexfile.Apex(p)
	except apexfile.Failure as e:
		return p, [str(e)]
	picture = os.path.join(package, "images", "apex", a.name + ".img")
	if not os.path.exists(picture) or sha(picture) != hashlib.sha256(a.payload).hexdigest():
		return a.name, [f"{picture}: is missing or differs from the payload"]
	return a.name, []


# --- second reader ------------------------------------------------------------------------------

_HEAD = re.compile(r"^Inode: (\d+)\s+Type: (\S.*?)\s+Mode:\s+(\d+)")
_OWNER = re.compile(r"^User:\s+(\d+)\s+Group:\s+(\d+)\s+Project:\s+\d+\s+Size: (\d+)")
_ATTR = re.compile(r"^  (\S+) \((\d+)\)(?: = (.*))?$")
_LARGE = re.compile(r"^debugfs: ea_get -x <(\d+)> (\S+)$")
_HEX = re.compile(r"^(\S+) \((\d+)\) = ([0-9a-f ]*)$")
_KINDS = {"regular": "f", "directory": "d", "symlink": "l", "character special": "c", "block special": "b", "FIFO": "p", "socket": "s"}


def _value(t, n):
	"""debugfs prints a value as text in quotes with octal escapes, or as hex bytes."""
	if t.startswith('"'):
		b = re.sub(rb"\\([0-7]{3}|.)", lambda m: bytes([int(m[1], 8)]) if len(m[1]) == 3 else m[1], t[1:-1].encode("latin-1"))
	else:
		b = bytes.fromhex(t)
	if len(b) != n:
		raise ValueError(f"debugfs: attribute value with {len(b)} instead of {n} bytes")
	return b


def _against(order):
	"""One ext4 image: contents by rdump, attributes by stat, both compared with the table."""
	package, image, work = order
	picture = os.path.join(package, "images", *(["apex", image[5:]] if image.startswith("apex:") else [image])) + ".img"
	with filesystem.open_it(picture) as fs:
		if fs.name != "ext4":
			return image, 0, [], f"{fs.name}, there is no second reader for it here"
	lines = unpack.read_table(os.path.join(package, "attribute", image.replace(":", "-") + ".tsv"))
	head_part = b"" if image == "system" else b"/apex/" + image[5:].encode() if image.startswith("apex:") else b"/" + image.encode()
	errors = []
	with tempfile.TemporaryDirectory(dir=work) as t:
		os.mkdir(os.path.join(t, "tree"))
		commands = os.path.join(t, "commands")
		with open(commands, "w") as f:
			f.writelines(f"stat <{z['inode']}>\n" for z in lines)
		r = subprocess.run(["debugfs", "-R", f"rdump / {t}/tree", picture], capture_output=True, text=True)
		silent = ("Operation not permitted while changing ownership", "debugfs 1.")
		errors += [f"{image}: debugfs: {l}" for l in r.stderr.splitlines() if l.strip() and not any(s in l for s in silent)]
		r = subprocess.run(["debugfs", "-f", commands, picture], capture_output=True, encoding="latin-1")
		inodes, nr, long_ = {}, None, set()
		for l in r.stdout.split("\n"):
			if m := _HEAD.match(l):
				nr = int(m[1])
				inodes[nr] = {"kind": _KINDS.get(m[2], m[2]), "rights": m[3], "x": {}}
			elif nr is not None and (m := _OWNER.match(l)):
				inodes[nr].update(uid=m[1], gid=m[2], size=m[3])
			elif nr is not None and (m := _ATTR.match(l)):
				if m[3] is None:
					long_.add((nr, m[1]))  # stat names values of 40 bytes and more, but does not print them
				else:
					inodes[nr]["x"][m[1]] = _value(m[3], int(m[2]))
		with open(commands, "w") as f:
			f.writelines(f"ea_get -x <{i}> {n}\n" for i, n in sorted(long_))
		r = subprocess.run(["debugfs", "-f", commands, picture], capture_output=True, encoding="latin-1") if long_ else None
		for l in r.stdout.split("\n") if r else ():
			if m := _LARGE.match(l):
				nr = int(m[1])
			elif m := _HEX.match(l):
				inodes[nr]["x"][m[1]] = _value(m[3], int(m[2]))
		root = os.path.join(os.fsencode(t), b"tree")
		seen = set()
		for z in lines:
			rel = raw(z["path"])[len(head_part):].lstrip(b"/")
			p = os.path.join(root, rel) if rel else root
			seen.add(p)
			i = inodes.get(int(z["inode"]))
			if i is None:
				errors.append(f"{image}{z['path']}: debugfs does not know the inode")
				continue
			x = {}
			if z["selinux"]:
				x["security.selinux"] = raw(z["selinux"]) + b"\0"
			if z["capability"]:
				x["security.capability"] = bytes.fromhex(z["capability"])
			x.update((n, bytes.fromhex(v)) for n, _, v in (e.partition("=") for e in z["xattr"].split(",") if e))
			actual = (i["kind"], int(i["rights"], 8), i["uid"], i["gid"], i["size"], i["x"])
			expected = (z["kind"], int(z["rights"], 8), z["uid"], z["gid"], z["size"], x)
			if actual != expected:
				errors.append(f"{image} {z['path']}: {actual} instead of {expected}")
			if z["kind"] == "f" and sha(p) != z["sha256"]:
				errors.append(f"{image} {z['path']}: contents differ from debugfs")
			if z["kind"] == "l" and os.readlink(p) != raw(z["target"]):
				errors.append(f"{image} {z['path']}: link target differs from debugfs")
		for v, o, d in os.walk(root):
			errors += [f"{image} {text(os.path.join(v, n)[len(root):])}: only in debugfs" for n in o + d if os.path.join(v, n) not in seen]
	return image, len(lines), errors, None


def crosscheck(package, pool):
	if not shutil.which("debugfs"):
		return ["debugfs is missing (e2fsprogs)"]
	work = os.path.join(package, ".crosscheck")
	os.makedirs(work, exist_ok=True)
	names = list(payload.ALLOWED) + ["apex:" + z["name"] for z in unpack.read_table(os.path.join(package, "apex.tsv"))]
	n, errors, without = 0, [], []
	try:
		for image, m, f, reason in pool.map(_against, ((package, a, work) for a in names)):
			n += m
			errors += f
			if reason:
				without.append(f"{image} ({reason})")
	finally:
		shutil.rmtree(work)
	print(f"Cross-check: {n} entries from {len(names) - len(without)} ext4 images, contents, rights, owner, size and attributes "
	      f"against debugfs, {len(errors)} differences")
	for o in without:
		print(f"SKIP {o}")
	return errors


def main(a):
	commands = {"part1": part1, "crosscheck": crosscheck}
	if len(a) != 2 or a[0] not in commands:
		print("check.py part1|crosscheck <package folder>", file=sys.stderr)
		return 2
	with ProcessPoolExecutor(int(os.environ.get("JOBS", "8"))) as pool:
		errors = commands[a[0]](os.path.abspath(a[1]), pool)
	for f in errors[:50]:
		print("FAIL", f)
	print("OK" if not errors else f"{len(errors)} ERROR")
	return bool(errors)


if __name__ == "__main__":
	try:
		sys.exit(main(sys.argv[1:]))
	except (payload.Failure, filesystem.Failure, apexfile.Failure, OSError, ValueError) as e:
		print(f"ERROR: {type(e).__name__}: {e}", file=sys.stderr)
		sys.exit(1)
