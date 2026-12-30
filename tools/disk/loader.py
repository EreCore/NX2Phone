# SPDX-License-Identifier: GPL-2.0-or-later
# The tree of the device as the tables describe it, and the search of the loader in it:
# which library a program really gets, through which links, in which namespace.
# Project maintainer: EreCore (Dean Schroeder)
#
# Rules: bionic/linker/linker.cpp and the lists that linkerconfig reads
# (/system/etc/linker.config.pb and the manifests of the modules).
import mmap
import os

import apexfile
import unpack
import elffile


class Failure(Exception):
	pass


class Tree:
	"""All files of the package at their places on the device; later layers cover earlier ones."""

	def __init__(self, package):
		self.package = package
		self.e = {}        # path on the device -> row of the table; "file" may be an absolute path of an overlay
		self._elf = {}
		lines = unpack.read_table(os.path.join(package, "attribute.tsv"))
		# folders of the root that a partition is mounted on are covered by its root
		for z in sorted(lines, key=lambda z: z["image"] != "system"):
			if not z["path"].endswith("/lost+found"):
				self.e[z["path"]] = z

	def source(self, z):
		"""Where the contents of a row lie on this PC."""
		return os.path.join(os.fsencode(self.package), unpack.raw(z["file"]))

	def sequence(self, where):
		"""Resolves links as the kernel does, inside the tree. Returns (real path or None, links used)."""
		pending, here, links = where.strip("/").split("/"), "", []
		while pending:
			t = pending.pop(0)
			if t in ("", "."):
				continue
			if t == "..":
				here = here.rpartition("/")[0]
				continue
			p = f"{here}/{t}"
			z = self.e.get(p)
			if z is None:
				return None, links
			if z["kind"] == "l":
				links.append(p)
				if len(links) > 40:
					raise Failure(f"{where}: links in a circle")
				if z["target"].startswith("/"):
					here = ""
				pending = z["target"].strip("/").split("/") + pending
			else:
				here = p
		return here or "/", links

	def elf(self, where):
		"""The ELF at a real path, or None if the file is something else."""
		if where not in self._elf:
			z = self.e[where]
			e = None
			if z["kind"] == "f" and int(z["size"]) > 64 and "data" not in z:
				with open(self.source(z), "rb") as f:
					if f.read(4) == b"\x7fELF":
						m = mmap.mmap(f.fileno(), 0, prot=mmap.PROT_READ)
						e = elffile.Elf(m, where)
			self._elf[where] = e
		return self._elf[where]


def _listing(b, nr):
	return [x.decode("ascii") for k, x in apexfile.fields(b) if k == nr and isinstance(x, (bytes, memoryview))]


class Loader:
	"""Namespaces: "system" (also system_ext and product), "apex:<name>", "vendor" (also odm and passthrough HALs)."""

	def __init__(self, tree):
		self.b = tree
		b = self._read("/system/etc/linker.config.pb")
		self.system_provides, self.system_needs = set(_listing(b, 3)), set(_listing(b, 4))
		self.provides, self.needs = {}, {}
		for p in list(tree.e):
			if p.startswith("/apex/") and p.endswith("/apex_manifest.pb") and p.count("/") == 3:
				name = p.split("/")[2]
				m = self._read(p)
				self.provides[name], self.needs[name] = set(_listing(m, 7)), set(_listing(m, 8))
				k = f"/apex/{name}/etc/linker.config.pb"
				if k in tree.e:
					b = self._read(k)
					self.provides[name] |= set(_listing(b, 3))
					self.needs[name] |= set(_listing(b, 4))
		self.llndk = set(self._read("/system/etc/llndk.libraries.txt").decode("ascii").split())

	def _read(self, where):
		with open(self.b.source(self.b.e[where]), "rb") as f:
			return f.read()

	def space(self, where):
		"""Namespace a program starts in, from its place."""
		t = where.split("/")
		if t[1] == "apex":
			return "apex:" + t[2]
		return "vendor" if t[1] in ("vendor", "odm") else "system"

	def _in(self, folder, name):
		for o in folder:
			real, links = self.b.sequence(f"{o}/{name}")
			if real and self.b.e[real]["kind"] == "f":
				return f"{o}/{name}", real, links
		return None

	def finder(self, name, space, lib, bootstrap):
		"""Returns (path as found, real path, links, namespace of the library) or None."""
		if name.startswith("/"):
			t = self._in([""], name[1:]) if name.count("/") > 1 else None
			return t and (*t, space)
		if space == "system":
			folder = [f"/system/{lib}", f"/system_ext/{lib}", f"/product/{lib}"]
			if bootstrap:
				folder.insert(0, f"/system/{lib}/bootstrap")
			if t := self._in(folder, name):
				return *t, space
			if name in self.system_needs:
				return self._from_module(name, lib, None)
			return None
		if space == "vendor":
			if t := self._in([f"/odm/{lib}", f"/vendor/{lib}", f"/vendor/{lib}/egl", f"/vendor/{lib}/hw"], name):
				return *t, space
			return self.finder(name, "system", lib, bootstrap) if name in self.llndk else None
		module = space[5:]
		if t := self._in([f"/apex/{module}/{lib}"], name):
			return *t, space
		if name in self.needs.get(module, ()) and (t := self._from_module(name, lib, module)):
			return t
		return self.finder(name, "system", lib, bootstrap) if name in self.system_provides else None

	def _from_module(self, name, lib, besides):
		for m in sorted(self.provides):
			if m != besides and name in self.provides[m] and (t := self._in([f"/apex/{m}/{lib}"], name)):
				return *t, "apex:" + m
		return None

	def finish(self, start):
		"""Everything the given files load through DT_NEEDED.

		start: [(path, reason)]. Returns ({path: reason}, [what is missing]). Links on the way are included.
		"""
		inside, missing, done = {}, [], set()
		pending = [(p, g, None, None) for p, g in start]
		while pending:
			where, reason, space, boot = pending.pop(0)
			real, links = self.b.sequence(where)
			if real is None:
				missing.append(f"{where} ({reason})")
				continue
			for l in links:
				inside.setdefault(l, reason)
			inside.setdefault(real, reason)
			e = self.b.elf(real)
			if e is None:
				z = self.b.e[real]
				if z["kind"] == "f" and (script := self._script(z)):
					pending.append((script, f"interpreter of {real}", None, None))
				continue
			space = space or self.space(where if where.startswith("/apex/") else real)
			if e.interpreter:
				boot = "/bootstrap/" in e.interpreter
				pending.append((e.interpreter, f"loader of {real}", None, None))
			if (real, space, boot) in done:
				continue
			done.add((real, space, boot))
			lib = "lib64" if e.bits == 64 else "lib"
			for n in e.needs:
				t = self.finder(n, space, lib, bool(boot))
				if t is None:
					missing.append(f"{n} for {real} (namespace {space})")
					continue
				found, _, _, fresh = t
				pending.append((found, f"needed by {real}", fresh, boot))
		return inside, missing

	def order(self, where):
		"""The libraries of a program in the order in which bionic's linker maps them.

		find_libraries() in linker.cpp: it reads them level by level, each once, and maps them in the same
		order, now that its shuffling is off (adapt.py). ld-android.so is the linker itself.
		"""
		real, _ = self.b.sequence(where)
		e = self.b.elf(real)
		boot = "/bootstrap/" in (e.interpreter or "")
		lib = "lib64" if e.bits == 64 else "lib"
		pending, da, sequence = [(n, self.space(where)) for n in e.needs], set(), []
		while pending:
			name, space = pending.pop(0)
			if name == "ld-android.so":
				continue
			t = self.finder(name, space, lib, boot)
			if t is None:
				return None
			_, dest, _, fresh = t
			if (dest, fresh) in da:
				continue
			da.add((dest, fresh))
			sequence.append(dest)
			pending += [(n, fresh) for n in self.b.elf(dest).needs]
		return sequence

	def _script(self, z):
		with open(self.b.source(z), "rb") as f:
			k = f.read(256)
		if not k.startswith(b"#!"):
			return None
		w = k[2:].split(b"\n")[0].split()
		return w[0].decode("ascii") if w and w[0].startswith(b"/") else None

	def late_load(self, files):
		"""Libraries that files of the selection name in their data but neither link nor contain: dlopen() candidates."""
		da = {p.rpartition("/")[2] for p in files}
		candidates = {}
		for p in files:
			if self.b.e[p]["kind"] == "f" and (e := self.b.elf(p)):
				for n in e.named_libraries():
					if n not in da:
						candidates.setdefault(n, []).append(p)
		return candidates
