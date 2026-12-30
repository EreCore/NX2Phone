#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: GPL-2.0-or-later
# Makes a disk for the simulator or the console from the unpacked package and a list:
# ext4 with the right owners, modes, capabilities and SELinux labels, in files of 1 GiB.
# Project maintainer: EreCore (Dean Schroeder)
#
#   disk.py <package folder> <list> <target folder> [--over <folder>]... [--mib <size>] [--name root] [--list-only]
#
#   <list>     a file of selection/
#   --over    files of our own on top; the folder looks like the root of the device. Owner, rights
#              and labels follow the rules of the original (rules.py). Exceptions are in a file
#              "rights.txt" at the top of the folder: <path> <rights> <uid> <gid> [label]
#
# Result: <target>/<name>.000 ... and <target>/contents.tsv, every file with its attributes, its checksum
# and the reason why it is on the disk. The finished image is read back and compared with that table.
import argparse
import concurrent.futures
import fnmatch
import hashlib
import io
import os
import re
import shutil
import stat
import subprocess
import sys
import tarfile
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import unpack  # noqa: E402
import filesystem  # noqa: E402
import elffile  # noqa: E402
import loader  # noqa: E402
import rules  # noqa: E402
import languages  # noqa: E402

MIB = 1 << 20
SEGMENT = 1 << 30
COLUMNS = ("path", "kind", "rights", "uid", "gid", "size", "mtime", "selinux", "capability", "xattr", "target", "sha256", "source", "reason")


class Failure(Exception):
	pass


class Selection:
	"""Reads a list and collects paths of the device with the reason for each."""

	def __init__(self, tree, load):
		self.b, self.l = tree, load
		self.inside = {}       # path -> reason
		self.fresh = {}        # rows of files that are not from the package
		self.allowed = []    # names that may be missing at run time: (pattern, reason)
		self.mib = None
		self.module = {}
		self.messages = []
		self._labels = None

	def parse(self, listing, depth=0):
		if depth > 5:
			raise Failure(f"{listing}: lists call each other in a circle")
		commands = {"program": self._program, "load": self._late_load, "file": self._file, "links": self._links,
		           "services": self._services, "module": self._module, "folder": self._folder, "all": self._everything}
		later = []
		with open(listing, encoding="utf-8") as f:
			for nr, line in enumerate(f, 1):
				contents, _, reason = line.partition("#")
				w = contents.split()
				if not w:
					continue
				location, reason = f"{os.path.basename(listing)}:{nr}", reason.strip()
				if w[0] == "include" and len(w) == 2:
					self.parse(os.path.join(os.path.dirname(listing), w[1]), depth + 1)
				elif w[0] == "proprietary" and len(w) == 2:
					later.append((location, w[0], os.path.join(os.path.dirname(listing), w[1]), reason))
				elif w[0] == "size" and len(w) == 2:
					self.mib = int(w[1])
				elif (w[0] in ("drop", "missing") and len(w) == 2) or w == ["no32bit"]:
					if not reason:
						raise Failure(f"{location}: {w[0]} without a reason")
					# removing works on the finished selection, wherever the line stands
					later.append((location, w[0], w[-1], reason))
				elif w[0] in commands:
					commands[w[0]](location, w[1:], reason or f"{w[0]} in {location}")
				else:
					raise Failure(f"{location}: unknown command {contents.strip()!r}")
		for location, what, pattern, reason in later:
			if what == "missing":
				self.allowed.append((pattern, reason))
			elif what == "no32bit":
				self._no32bit(location)
			elif what == "proprietary":
				self._proprietary(location, pattern)
			else:
				self._drop(location, pattern)

	def _take(self, where, reason):
		self.inside.setdefault(where, reason)

	def _pattern(self, location, pattern):
		"""Paths for a pattern. "/x/**" is the folder with everything below it, "*" stays inside one name."""
		if pattern.endswith("/**"):
			o = pattern[:-3]
			t = [p for p in self.b.e if p == o or p.startswith(o + "/")]
		elif re.search(r"[*?\[]", pattern):
			n = pattern.count("/")
			t = [p for p in self.b.e if p.count("/") == n and fnmatch.fnmatchcase(p, pattern)]
		else:
			t = [pattern] if pattern in self.b.e else []
		if not t:
			raise Failure(f"{location}: {pattern} is not in the package")
		return sorted(t)

	def _finish(self, location, start):
		inside, missing = self.l.finish(start)
		if missing:
			raise Failure(f"{location}: cannot be resolved: " + "; ".join(missing))
		for p, g in inside.items():
			self._take(p, g)

	def _program(self, location, w, reason):
		self._finish(location, [(p, reason) for m in w for p in self._pattern(location, m)])

	def _late_load(self, location, w, reason):
		for n in w:
			t = (n,) if n.startswith("/") else self.l.finder(n, "system", "lib64", False)
			if t is None:
				raise Failure(f"{location}: the loader does not find {n}")
			self._finish(location, [(t[0], f"loaded later: {reason}")])

	def _file(self, location, w, reason):
		for m in w:
			for p in self._pattern(location, m):
				real, links = self.b.sequence(p)
				for x in links + ([real] if real else [p]):
					self._take(x, reason)

	def _links(self, location, w, reason):
		"""Links of a folder whose target is on the disk anyway, such as the commands of toybox."""
		for o in w:
			n = 0
			for p in self._pattern(location, o.rstrip("/") + "/*"):
				if self.b.e[p]["kind"] == "l":
					real, links = self.b.sequence(p)
					if real in self.inside and p not in self.inside:
						n += 1
						for x in links:
							self._take(x, reason)
			self.messages.append(f"{location}: {n} links from {o}")

	def _services(self, location, w, reason):
		"""Service files of a folder that start nothing but programs of the selection."""
		for o in w:
			included, excluded = [], []
			for p in self._pattern(location, o.rstrip("/") + "/*.rc"):
				with open(self.b.source(self.b.e[p]), encoding="utf-8") as f:
					programs = re.findall(r"^\s*service\s+\S+\s+(\S+)", f.read(), re.M)
				if programs and all((self.b.sequence(x)[0] or "?") in self.inside for x in programs):
					included.append(p)
				else:
					excluded.append(p.rpartition("/")[2])
			for p in included:
				self._take(p, reason)
			self.messages.append(f"{location}: {len(included)} service files from {o}, {len(excluded)} not, because their programs are missing")

	def _module(self, location, w, reason):
		for m in w:
			self._file(location, [f"/apex/{m}/**"], reason)

	def _everything(self, location, w, reason):
		for p in self.b.e:
			self._take(p, reason)

	def _folder(self, location, w, reason):
		"""A folder of our own: folder <path> [mode uid gid [label]]"""
		if len(w) not in (1, 4, 5):
			raise Failure(f"{location}: folder <path> [<rights> <uid> <gid> [<label>]]")
		if w[0] in self.b.e:
			self._take(w[0], reason)
			return
		mode, uid, gid, _ = rules.owner(w[0], True)
		if len(w) > 1:
			mode, uid, gid = int(w[1], 8), int(w[2]), int(w[3])
		self.own(w[0], {"kind": "d", "rights": f"{mode:04o}", "uid": str(uid), "gid": str(gid), "size": "0",
		                   "selinux": w[4] if len(w) > 4 else None, "capability": "", "target": "", "sha256": "", "file": ""}, reason)

	def _no32bit(self, location):
		"""Drops 32-bit programs and libraries, the links to them, and folders that are empty then."""
		old = {p for p in self.inside if self.b.e[p]["kind"] == "f" and (e := self.b.elf(p)) and e.bits == 32}
		links = {p for p in self.inside if self.b.e[p]["kind"] == "l" and self.b.sequence(p)[0] in old}
		for p in old | links:
			del self.inside[p]
		empty = 0
		for p in sorted(self.inside, key=len, reverse=True):
			if self.b.e[p]["kind"] == "d" and p.rpartition("/")[2] in ("lib", "bionic", "hwasan", "bootstrap", "hw", "arm") and \
			   any(q.startswith(p + "/") for q in self.b.e) and not any(q.startswith(p + "/") for q in self.inside):
				del self.inside[p]
				empty += 1
		self.messages.append(f"{location}: {len(old)} files with 32 bit, {len(links)} links to them and {empty} empty folders left out")

	def _drop(self, location, pattern):
		o = pattern[:-3] if pattern.endswith("/**") else None
		t = [p for p in self.inside if (p == o or p.startswith(o + "/") if o else fnmatch.fnmatchcase(p, pattern) and
		     p.count("/") == pattern.count("/"))]
		if not t:
			raise Failure(f"{location}: {pattern} is not in the selection at all")
		for p in t:
			del self.inside[p]
		self.messages.append(f"{location}: {len(t)} entries left out ({pattern})")

	def _proprietary(self, location, listing):
		"""What belongs to Google and must not be passed on (selection/proprietary.txt), and folders that held nothing else."""
		with open(listing, encoding="utf-8") as f:
			t = {z.strip() for z in f if z.startswith("/")} & set(self.inside)
		for p in t:
			del self.inside[p]
		empty = {os.path.dirname(p) for p in t}
		for o in sorted(empty & set(self.inside), key=len, reverse=True):
			if not any(p.startswith(o + "/") for p in self.inside):
				del self.inside[o]
		self.messages.append(f"{location}: {len(t)} proprietary files left out")

	def own(self, where, z, reason):
		"""Adds a file that is not from the package. Attributes that are missing follow the rules of the original."""
		z = dict(z, path=where, image="own", xattr=z.get("xattr", ""), mtime=z.get("mtime", str(TIME_)))
		if z["selinux"] is None:
			z["selinux"] = self.labels().finder(where, z["kind"]) or ""
			if not z["selinux"]:
				raise Failure(f"{where}: no rule for a label fits, please name it in rights.txt")
		self.b.e[where] = z
		self.fresh[where] = z
		self.inside[where] = reason

	def labels(self):
		if self._labels is None:
			def parse(p):
				z = self.b.e.get(p)
				if z is None:
					return None
				with open(self.b.source(z), "rb") as f:
					return f.read()
			self._labels = rules.from_tree(parse)
		return self._labels

	def above(self, folder):
		"""Lays a folder of our own files over the package."""
		rights = {}
		root = os.fsencode(os.path.abspath(folder))
		r = os.path.join(folder, "rights.txt")
		if os.path.exists(r):
			with open(r, encoding="utf-8") as f:
				for nr, line in enumerate(f, 1):
					w = line.partition("#")[0].split()
					if w:
						if len(w) not in (4, 5) or not w[0].startswith("/"):
							raise Failure(f"{r}:{nr}: <path> <rights> <uid> <gid> [<label>]")
						rights[w[0]] = w[1:]
		n = 0
		for v, sub, files in os.walk(root):
			sub.sort()
			for name in sorted(files + [u for u in sub]):
				p = os.path.join(v, name)
				if p == os.path.join(root, b"rights.txt"):
					continue
				where = unpack.text(p[len(root):])
				st = os.lstat(p)
				which = {stat.S_IFREG: "f", stat.S_IFDIR: "d", stat.S_IFLNK: "l"}.get(stat.S_IFMT(st.st_mode))
				if which is None:
					raise Failure(f"{p!r}: neither a file nor a folder nor a link")
				if which == "d" and where in self.b.e and where not in rights:
					self._take(where, f"folder of {folder}")
					continue
				mode, uid, gid, cap = rules.owner(where, which == "d")
				if which == "l":
					mode = 0o777
				label, old = None, self.b.e.get(where)
				as_before = which == "f" and old is not None and old["kind"] == "f" and where not in rights
				if where in rights:
					w = rights.pop(where)
					mode, uid, gid = int(w[0], 8), int(w[1]), int(w[2])
					label = w[3] if len(w) > 3 else None
				z = {"kind": which, "rights": f"{mode:04o}", "uid": str(uid), "gid": str(gid), "selinux": label, "capability": cap.hex(),
				     "size": str(st.st_size) if which != "d" else "0", "target": unpack.text(os.readlink(p)) if which == "l" else "",
				     "sha256": "", "file": unpack.text(p)}
				if as_before:   # another version of a file of the package: owner, rights and label stay
					for k in ("rights", "uid", "gid", "selinux", "capability"):
						z[k] = old[k]
				if which == "f":
					with open(p, "rb") as f:
						z["sha256"] = hashlib.file_digest(f, "sha256").hexdigest()
				self.b._elf.pop(where, None)
				self.own(where, z, f"file of our own from {os.path.basename(os.path.normpath(folder))}")
				n += 1
		if rights:
			raise Failure(f"{r}: paths that are not in the folder: {', '.join(sorted(rights))}")
		self.messages.append(f"{n} files, folders and links of our own from {folder}")

	def module_head(self):
		"""A module of which anything is on the disk needs its manifest, or linkerconfig does not link to it."""
		for m in {p.split("/")[2] for p in self.inside if p.startswith("/apex/") and p.count("/") > 2}:
			for n in ("apex_manifest.pb", "etc/linker.config.pb"):
				if (p := f"/apex/{m}/{n}") in self.b.e:
					self._take(p, "linkerconfig reads from it what the module offers and needs")

	def module_list(self):
		"""/apex/apex-info-list.xml, which apexd writes on a phone. linkerconfig and libvintf read it."""
		da = {p.split("/")[2] for p in self.inside if p.startswith("/apex/") and p.endswith("/apex_manifest.pb") and p.count("/") == 3}
		if not da:
			return None
		t = ['<?xml version="1.0" encoding="utf-8"?>', "<apex-info-list>"]
		for z in unpack.read_table(os.path.join(self.b.package, "apex.tsv")):
			if z["name"] in da:
				da.discard(z["name"])
				part = z["file"].split("/")[1].upper()
				t.append(f'    <apex-info moduleName="{z["name"]}" modulePath="{z["file"]}" preinstalledModulePath="{z["file"]}" '
				         f'versionCode="{z["version"]}" versionName="" isFactory="true" isActive="true" lastUpdateMillis="{TIME_}" '
				         f'provideSharedApexLibs="false" partition="{part}">\n    </apex-info>')
		if da:
			raise Failure(f"modules without an entry in apex.tsv: {sorted(da)}")
		return "\n".join(t + ["</apex-info-list>"]).encode("ascii")

	def libraries(self):
		"""For our runtime: which libraries each program loads at its start, in which order (rt/mm/mm.c, prep)."""
		number, l, p = {}, [], []
		for where in sorted(self.inside):
			if self.b.e[where]["kind"] != "f" or not (e := self.b.elf(where)) or not e.interpreter or "/bootstrap/" in e.interpreter:
				continue
			sequence = self.l.order(where)
			if not sequence or len(sequence) < 2:
				continue
			for f in sequence:
				if f not in number:
					number[f] = len(l)
					l.append(f"L {f}")
			p.append(f"P {where} " + " ".join(str(number[f]) for f in sequence))
		return "\n".join(l + p + [""]).encode("ascii")

	def add_folders(self):
		"""Every folder above a file belongs to the disk, with its own attributes."""
		for p in list(self.inside):
			o = p
			while o != "/":
				o = o.rpartition("/")[0] or "/"
				if o in self.inside:
					continue
				if o not in self.b.e:
					raise Failure(f"{p}: the folder {o} is in no table, please create it with \"folder\"")
				if self.b.e[o]["kind"] != "d":
					raise Failure(f"{p}: {o} is not a folder")
				self._take(o, "folder")

	def check(self):
		"""What the selection names but does not contain. Libraries need a decision, dangling links are reported."""
		pending = []
		for n, from_ in sorted(self.l.late_load([p for p in self.inside if self.b.e[p]["kind"] == "f"]).items()):
			# the loader itself only holds the list of names that old apps may still open
			from_ = [p for p in from_ if not p.endswith("/linker64")]
			if from_ and not any(fnmatch.fnmatchcase(n, m) for m, _ in self.allowed):
				pending.append(f"{n} (named in {', '.join(p.rpartition('/')[2] for p in from_[:3])})")
		if pending:
			raise Failure("Candidates for loading without a decision (load or missing in the list):\n  " + "\n  ".join(pending))
		for p in sorted(self.inside):
			if self.b.e[p]["kind"] == "l":
				real, _ = self.b.sequence(p)
				if real is None or real not in self.inside:
					self.messages.append(f"Link without a target on the disk: {p} -> {self.b.e[p]['target']}")


TIME_ = 1230768000  # the build gives every file 2009-01-01, ours get the same


def tar_stream(dest, lines, tree):
	"""Writes contents, modes and owners as a tar for mke2fs. Labels follow later, mke2fs skips them."""
	with tarfile.open(fileobj=dest, mode="w|", format=tarfile.PAX_FORMAT, bufsize=1 << 20) as t:
		for z in lines:
			i = tarfile.TarInfo("." + ("" if z["path"] == "/" else unpack.raw(z["path"]).decode("utf-8", "surrogateescape")))
			i.mode, i.uid, i.gid, i.mtime = int(z["rights"], 8), int(z["uid"]), int(z["gid"]), float(z["mtime"])
			if i.mtime.is_integer():
				i.mtime = int(i.mtime)
			if z["kind"] == "d":
				i.type = tarfile.DIRTYPE
			elif z["kind"] == "l":
				i.type, i.linkname = tarfile.SYMTYPE, unpack.raw(z["target"]).decode("utf-8", "surrogateescape")
			elif z["kind"] in "cb":
				i.type = tarfile.CHRTYPE if z["kind"] == "c" else tarfile.BLKTYPE
				i.devmajor, i.devminor = (int(x) for x in z["target"].split(":"))
			elif z["kind"] == "f":
				i.size = int(z["size"])
				with (io.BytesIO(z["data"]) if "data" in z else open(tree.source(z), "rb")) as f:
					t.addfile(i, f)
				continue
			else:
				raise Failure(f"{z['path']}: type {z['kind']} does not go on the disk")
			t.addfile(i)


def set_attributes(picture, lines, work):
	"""Sets labels and capabilities with debugfs, by inode number."""
	with filesystem.open_it(picture) as fs:
		numbers = {unpack.text(p): k.nr for p, k in filesystem.walk_tree(fs)}
	values, commands = {}, []
	for z in lines:
		x = {}
		if z["selinux"]:
			x["security.selinux"] = unpack.raw(z["selinux"]) + b"\0"
		if z["capability"]:
			x["security.capability"] = bytes.fromhex(z["capability"])
		for e in filter(None, z["xattr"].split(",")):
			n, _, v = e.partition("=")
			x[n] = bytes.fromhex(v)
		for n, v in x.items():
			if v not in values:
				values[v] = os.path.join(work, f"value{len(values)}")
				with open(values[v], "wb") as f:
					f.write(v)
			commands.append(f"ea_set -f {values[v]} <{numbers[z['path']]}> {n}\n")
	p = os.path.join(work, "commands")
	with open(p, "w", encoding="ascii") as f:
		f.writelines(commands)
	r = subprocess.run(["debugfs", "-w", "-f", p, picture], capture_output=True, text=True, env=ENVIRONMENT)
	bad = [l for l in r.stderr.splitlines() if l.strip() and not l.startswith("debugfs 1.")]
	bad += [l for l in r.stdout.splitlines() if l.strip() and not l.startswith("debugfs: ea_set ")]
	if r.returncode or bad:
		raise Failure("debugfs: " + "; ".join(bad[:5]))
	return len(commands)


def compare(picture, lines):
	"""Reads the finished image back with our own reader and compares every file and attribute with the table."""
	expected = {z["path"]: z for z in lines}
	errors, n = [], 0
	with filesystem.open_it(picture) as fs:
		for p, k in filesystem.walk_tree(fs):
			where = unpack.text(p)
			if where == "/lost+found":
				continue
			z = expected.pop(where, None)
			n += 1
			if z is None:
				errors.append(f"{where}: too much")
				continue
			if k.which == "f":
				h = hashlib.sha256()
				state = 0
				for offs, d in fs.chunks(k):
					h.update(bytes(offs - state))
					h.update(d)
					state = offs + len(d)
				h.update(bytes(k.n_bytes - state))
				contents = h.hexdigest()
			else:
				contents = unpack.text(fs.contents(k)) if k.which == "l" else ""
			actual = unpack.line(b"", "", p, k, "", "")
			d = dict(zip(unpack.COLUMNS, actual))
			for s in ("kind", "rights", "uid", "gid", "mtime", "selinux", "capability", "xattr"):
				if str(d[s]) != z[s]:
					errors.append(f"{where}: {s} {d[s]} instead of {z[s]}")
			if k.which in "fl" and str(k.n_bytes) != z["size"]:
				errors.append(f"{where}: {k.n_bytes} instead of {z['size']} bytes")
			if contents != (z["sha256"] if k.which == "f" else z["target"] if k.which == "l" else ""):
				errors.append(f"{where}: other contents")
	return n, errors + [f"{p}: is missing" for p in expected]


ENVIRONMENT = {"PATH": "/usr/bin:/bin", "LC_ALL": "C", "SOURCE_DATE_EPOCH": str(TIME_), "E2FSPROGS_FAKE_TIME": str(TIME_), "DEBUGFS_PAGER": "cat"}


def build(lines, tree, dest, name, mib):
	"""Makes the image beside its place, checks it, then cuts it into files of 1 GiB."""
	os.makedirs(dest, exist_ok=True)
	# the same contents give the same file system identity, so equal lists give equal disks
	ident = hashlib.sha256(repr([(z["path"], z["rights"], z["uid"], z["gid"], z["selinux"], z["sha256"]) for z in lines]).encode()).hexdigest()
	uuid = f"{ident[:8]}-{ident[8:12]}-5{ident[13:16]}-8{ident[17:20]}-{ident[20:32]}"
	with tempfile.TemporaryDirectory(dir=dest, prefix=".build-") as work:
		picture = os.path.join(work, "picture")
		with open(picture, "wb") as f:
			f.truncate(mib * MIB)
		command = ["mke2fs", "-q", "-t", "ext4", "-b", "4096", "-I", "256", "-U", uuid, "-L", name[:16],
		          "-E", f"lazy_itable_init=0,lazy_journal_init=0,hash_seed={uuid}", "-d", "-", picture]
		with subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=ENVIRONMENT) as p:
			try:
				tar_stream(p.stdin, lines, tree)
				p.stdin.close()
			except BrokenPipeError:
				pass
			out = p.stdout.read().decode("utf-8", "replace")
		if p.returncode or out.strip():
			raise Failure(f"mke2fs ({p.returncode}): {out.strip()[:500]}")
		n = set_attributes(picture, lines, work)
		r = subprocess.run(["e2fsck", "-fn", picture], capture_output=True, text=True, env=ENVIRONMENT)
		if r.returncode:
			raise Failure("e2fsck: " + r.stdout[-800:])
		m, errors = compare(picture, lines)
		if errors:
			raise Failure(f"{len(errors)} differences on the finished disk:\n  " + "\n  ".join(errors[:20]))
		print(f"{m} entries read back and compared (contents, rights, owner, labels, capabilities), {n} attributes set, e2fsck clean")
		for old in os.listdir(dest):
			if re.fullmatch(re.escape(name) + r"\.\d{3}", old):
				os.unlink(os.path.join(dest, old))
		parts = max(1, (mib * MIB + SEGMENT - 1) // SEGMENT)
		if parts == 1:
			os.rename(picture, os.path.join(dest, f"{name}.000"))
		else:
			with open(picture, "rb") as f:
				for i in range(parts):
					with open(os.path.join(dest, f"{name}.{i:03d}"), "wb") as g:
						rest = min(SEGMENT, mib * MIB - i * SEGMENT)
						while rest:
							b = f.read(min(rest, 4 * MIB))
							g.write(b)
							rest -= len(b)
	return parts


def register(z, file_name):
	"""Another file takes the place of a row's contents; everything else about it stays."""
	with open(file_name, "rb") as f:
		z.update(file=file_name, size=str(os.fstat(f.fileno()).st_size), sha256=hashlib.file_digest(f, "sha256").hexdigest())


def prepare(lines, tree, program, store):
	"""Does to all code once what the loader would do at every start of a program (prepare.c). What was done before is taken from the store."""
	t = os.environ.get("NX2P_TOOLS", os.path.join(os.path.dirname(os.path.abspath(__file__)), "../../external/toolchain/host/usr/bin"))
	arm = f"{t}/../aarch64-linux-gnu"
	command = [f"{t}/qemu-aarch64", "-L", arm, "-E", f"LD_LIBRARY_PATH={arm}/lib:{arm}/lib64", program]
	with open(program, "rb") as f:
		version = hashlib.file_digest(f, "sha256").hexdigest()[:12]
	store = os.path.join(store, version)
	os.makedirs(store, exist_ok=True)
	elfs = [z for z in lines if z["kind"] == "f" and (e := tree.elf(z["path"])) and e.bits == 64]
	pending = {z["sha256"]: z for z in elfs if not os.path.exists(os.path.join(store, z["sha256"])) and not os.path.exists(os.path.join(store, z["sha256"] + ".nothing"))}
	pending = sorted(pending.values(), key=lambda z: -int(z["size"]))

	def the_run(part):
		stdin_text = "".join(f"{os.fsdecode(tree.source(z))}\t{store}/{z['sha256']}.new\t{z['path']}\n" for z in part)
		p = subprocess.run(command, input=stdin_text, capture_output=True, text=True, env={**ENVIRONMENT, "LD_LIBRARY_PATH": f"{t}/../lib"})
		lines_ = [x.split(" ", 2) for x in p.stdout.splitlines() if re.match(r"-?\d+ \d+ /", x)]
		if p.returncode or len(lines_) != len(part):
			raise Failure(f"prepare: {p.stderr[-400:]}")
		for z, (rc, _, fresh) in zip(part, lines_):
			if rc == "1":
				os.replace(fresh, os.path.join(store, z["sha256"]))
			else:
				open(os.path.join(store, z["sha256"] + ".nothing"), "w").close()

	n = min(12, os.cpu_count() or 1)
	with concurrent.futures.ThreadPoolExecutor(n) as threads:
		list(threads.map(the_run, [x for i in range(n) if (x := pending[i::n])]))
	finished = 0
	for z in elfs:
		if os.path.exists(d := os.path.join(store, z["sha256"])):
			register(z, d)
			finished += 1
	print(f"{finished} of {len(elfs)} ELF files prepared for the loader, {len(pending)} of them new")


def shorten_languages(lines, tree, store):
	"""Only the languages of the console (languages.py)"""
	with open(languages.__file__, "rb") as f:
		store = os.path.join(store, "languages-" + hashlib.file_digest(f, "sha256").hexdigest()[:12])
	os.makedirs(store, exist_ok=True)
	apps = [z for z in lines if z["kind"] == "f" and z["path"].endswith(".apk") and int(z["size"]) > languages.START]
	before = after = 0
	with concurrent.futures.ProcessPoolExecutor(min(12, os.cpu_count() or 1)) as p:
		new = list(p.map(languages.short, [os.fsdecode(tree.source(z)) for z in apps], [os.path.join(store, z["sha256"]) for z in apps]))
	for z, fresh in zip(apps, new):
		if fresh:
			before += int(z["size"])
			register(z, fresh)
			after += int(z["size"])
	print(f"{sum(map(bool, new))} apps with the console's languages, {before / MIB:.0f} -> {after / MIB:.0f} MiB")


def symbols(out, tree):
	"""Every undefined symbol of the selection must be defined somewhere in it: the loader binds all of them at once."""
	provides, missing = {}, {}
	elfs = [(p, e) for p in out if tree.e[p]["kind"] == "f" and (e := tree.elf(p)) and e.dynamic]
	for p, e in elfs:
		for s in e.symbols():
			if s.defined:
				provides.setdefault((e.bits, s.name), set()).add(p)
	for p, e in elfs:
		for s in e.symbols():
			if not s.defined and not s.weak and (e.bits, s.name) not in provides:
				missing.setdefault(p, []).append(s.name)
	return len(elfs), missing


def main(argv):
	a = argparse.ArgumentParser(prog="disk.py", add_help=True)
	a.add_argument("package")
	a.add_argument("list")
	a.add_argument("target")
	a.add_argument("--over", action="append", default=[])
	a.add_argument("--mib", type=int)
	a.add_argument("--name", default="root")
	a.add_argument("--list-only", action="store_true")
	a.add_argument("--prepare", metavar="nx2prepare")
	a.add_argument("--languages", action="store_true")
	a.add_argument("--store", default=os.path.join(tempfile.gettempdir(), "nx2-disk"))
	a = a.parse_args(argv)
	if not re.fullmatch(r"[a-z][a-z0-9_-]{0,15}", a.name):
		raise Failure(f"{a.name}: a name may have small letters, digits, - and _")
	t0 = time.monotonic()
	tree = loader.Tree(os.path.abspath(a.package))
	out = Selection(tree, loader.Loader(tree))
	over = [os.path.abspath(o) for o in a.over]
	# our own files come first: a program of the list may need a library that only we bring
	for o in over:
		out.above(o)
	out.parse(a.list)
	# and what our own programs need
	own = [p for p in out.fresh if p in out.inside and out.fresh[p]["kind"] == "f" and tree.elf(p)]      # without what the list leaves out
	out._finish("files of our own", [(p, out.inside[p]) for p in own])
	out.module_head()
	if (b := out.module_list()) is not None and "/apex/apex-info-list.xml" not in out.inside:
		out.own("/apex/apex-info-list.xml", {"kind": "f", "rights": "0644", "uid": "0", "gid": "0", "selinux": None, "capability": "",
		           "size": str(len(b)), "target": "", "sha256": hashlib.sha256(b).hexdigest(), "file": ""}, "written by apexd otherwise")
		out.fresh["/apex/apex-info-list.xml"]["data"] = b
	# only with the adapted loader (adapt.py), otherwise the order is not right
	if "/apex/com.android.runtime/bin/linker64" in out.fresh:
		b = out.libraries()
		out.own("/vendor/etc/nx2_libraries.txt", {"kind": "f", "rights": "0644", "uid": "0", "gid": "0", "selinux": None, "capability": "",
		           "size": str(len(b)), "target": "", "sha256": hashlib.sha256(b).hexdigest(), "file": ""}, "order of the libraries for our runtime")
		out.fresh["/vendor/etc/nx2_libraries.txt"]["data"] = b
	out.add_folders()
	out.check()
	lines = [dict(tree.e[p]) for p in sorted(out.inside, key=unpack.raw)]
	n_elf, missing = symbols(out.inside, tree)
	if a.languages:
		shorten_languages(lines, tree, a.store)
	if a.prepare:
		prepare(lines, tree, a.prepare, a.store)
	for p, names in sorted(missing.items()):
		out.messages.append(f"{p}: nobody on the disk defines {len(names)} symbols, for example {', '.join(names[:3])}")
	total = sum((int(z["size"]) + 4095) // 4096 * 4096 for z in lines if z["kind"] == "f")
	mib = a.mib or out.mib or 0
	needed = int(total * 1.03 / MIB) + 16
	if not mib:
		mib = (needed + 64 + 63) // 64 * 64
	if mib < needed:
		raise Failure(f"{mib} MiB are too small, the contents need about {needed} MiB")
	for m in out.messages:
		print(m)
	kinds = {x: sum(z["kind"] == x for z in lines) for x in "fdl"}
	print(f"{kinds['f']} files, {kinds['d']} folders, {kinds['l']} links, {total / MIB:.1f} MiB, {n_elf} ELF files, "
	      f"{'each symbol is resolved' if not missing else f'{len(missing)} files with open symbols'}")
	os.makedirs(a.target, exist_ok=True)
	unpack.write_table(os.path.join(a.target, "contents.tsv"), COLUMNS, [
		[*(z[s] for s in COLUMNS[:-2]), z["file"], out.inside[z["path"]].replace("\t", " ")] for z in lines])
	if a.list_only:
		return 0
	parts = build(lines, tree, a.target, a.name, mib)
	print(f"{os.path.join(a.target, a.name)}.000{f' to .{parts - 1:03d}' if parts > 1 else ''}, {mib} MiB, {time.monotonic() - t0:.1f} s")
	return 0


if __name__ == "__main__":
	try:
		sys.exit(main(sys.argv[1:]))
	except (Failure, loader.Failure, elffile.Failure, rules.Failure, filesystem.Failure, OSError, ValueError) as e:
		print(f"ERROR: {e}", file=sys.stderr)
		sys.exit(1)
