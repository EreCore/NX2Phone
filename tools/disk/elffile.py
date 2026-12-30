# SPDX-License-Identifier: GPL-2.0-or-later
# Reads what the loader reads of an ELF file: segments, dynamic section, notes, names.
# Project maintainer: EreCore (Dean Schroeder)
#
# Only program headers count, as for the loader. Section headers are used where they exist to
# tell code from data, and an ELF without them is still complete.
import re
import struct
from collections import namedtuple

Symbol = namedtuple("Symbol", "name defined weak which val n_bytes")
PT_LOAD, PT_DYNAMIC, PT_INTERP, PT_NOTE, PT_PHDR, PT_TLS = 1, 2, 3, 4, 6, 7
PT_GNU_EH, PT_GNU_STACK, PT_GNU_RELRO, PT_GNU_PROPERTY = 0x6474e550, 0x6474e551, 0x6474e552, 0x6474e553
KINDS = {1: "REL", 2: "EXEC", 3: "DYN", 4: "CORE"}
MACHINES = {3: "x86", 40: "arm", 62: "x86-64", 183: "aarch64", 243: "riscv", 247: "bpf"}
_LIB = re.compile(rb"(?<![\w.+@-])((?:/[\w.+@${}-]+)*/)?((?:lib|android\.|vendor\.|com\.|server_|mapper\.)[\w.+@-]*\.so)(?![\w.+@-])")


class Failure(Exception):
	pass


class Elf:
	"""b: the whole file as bytes or memoryview."""

	def __init__(self, b, name="?"):
		self.b, self.name = b, name
		if len(b) < 52 or bytes(b[:4]) != b"\x7fELF" or b[4] not in (1, 2) or b[5] != 1:
			raise Failure(f"{name}: no ELF in little endian")
		self.bits = 64 if b[4] == 2 else 32
		if self.bits == 64:
			f = "<HHIQQQIHHHHHH"
		else:
			f = "<HHIIIIIHHHHHH"
		try:
			(kind_no, machine, _, self.start, ph, self.sh, _, _, ph_n, self.ph_count, sh_n, self.sh_count, self.sh_names) = struct.unpack_from(f, b, 16)
			self.which = KINDS.get(kind_no, str(kind_no))
			self.machine = MACHINES.get(machine, str(machine))
			self.sh_large = sh_n
			self.segments = []
			for i in range(self.ph_count):
				o = ph + i * ph_n
				if self.bits == 64:
					t, fl, off, va, _, fs, ms, al = struct.unpack_from("<IIQQQQQQ", b, o)
				else:
					t, off, va, _, fs, ms, fl, al = struct.unpack_from("<8I", b, o)
				if fs and off + fs > len(b):
					raise Failure(f"{name}: segment {i} behind the end of the file")
				self.segments.append((t, fl, off, va, fs, ms, al))
			self._dynamic()
			self._notes()
		except (struct.error, ValueError, UnicodeDecodeError) as e:
			raise Failure(f"{name}: {type(e).__name__}: {e}") from None

	def parts(self, which):
		return [s for s in self.segments if s[0] == which]

	def place(self, va, n=1):
		"""File offset of a virtual address."""
		for _, _, off, v, fs, _, _ in self.parts(PT_LOAD):
			if v <= va and va + n <= v + fs:
				return off + va - v
		raise Failure(f"{self.name}: address {va:#x} is in no segment")

	def text(self, off):
		stop = off
		b = self.b
		while b[stop]:
			stop += 1
		return bytes(b[off:stop]).decode("ascii")

	def _dynamic(self):
		self.needs, self.soname, self.runpath, self.interpreter = [], None, [], None
		self.dyn = {}
		for s in self.parts(PT_INTERP):
			self.interpreter = bytes(self.b[s[2]:s[2] + s[4]]).split(b"\0")[0].decode("ascii")
		entries = []
		for s in self.parts(PT_DYNAMIC):
			f, n = ("<qQ", 16) if self.bits == 64 else ("<iI", 8)
			for o in range(s[2], s[2] + s[4] - n + 1, n):
				t, v = struct.unpack_from(f, self.b, o)
				if t == 0:
					break
				entries.append((t, v))
				self.dyn.setdefault(t, v)
		self.dynamic = bool(self.parts(PT_DYNAMIC))
		if not entries or 5 not in self.dyn:
			return
		names = self.place(self.dyn[5])
		for t, v in entries:
			if t == 1:
				self.needs.append(self.text(names + v))
			elif t == 14:
				self.soname = self.text(names + v)
			elif t in (15, 29):
				self.runpath += self.text(names + v).split(":")

	def _notes(self):
		self.build_id, self.api, self.features, self.pad_segment, self.memtag = "", None, 0, None, None
		for t, _, off, _, fs, _, al in self.segments:
			if t not in (PT_NOTE, PT_GNU_PROPERTY):
				continue
			step = 8 if al == 8 else 4
			i, stop = off, off + fs
			while i + 12 <= stop:
				n_name, n_desc, kind_no = struct.unpack_from("<III", self.b, i)
				name = bytes(self.b[i + 12:i + 12 + n_name]).rstrip(b"\0")
				d = i + 12 + n_name + step - 1 & -step if step == 8 else i + 12 + (n_name + 3 & ~3)
				desc = self.b[d:d + n_desc]
				if d + n_desc > stop:
					raise Failure(f"{self.name}: note cut off")
				if name == b"GNU" and kind_no == 3:
					self.build_id = bytes(desc).hex()
				elif name == b"GNU" and kind_no == 5:
					j = 0
					while j + 8 <= n_desc:
						pt, pn = struct.unpack_from("<II", desc, j)
						if pt == 0xc0000000 and pn >= 4:  # AArch64: bit 0 BTI, bit 1 PAC, bit 2 GCS
							self.features |= struct.unpack_from("<I", desc, j + 8)[0]
						j += 8 + (pn + 7 & ~7)
				elif name == b"Android" and kind_no == 1 and n_desc >= 4:
					self.api = struct.unpack_from("<I", desc, 0)[0]
				elif name == b"Android" and kind_no == 4 and n_desc >= 4:
					self.memtag = struct.unpack_from("<I", desc, 0)[0]
				elif name == b"Android" and kind_no == 5 and n_desc >= 4:
					self.pad_segment = struct.unpack_from("<I", desc, 0)[0]
				i = d + (n_desc + step - 1 & -step)

	def _symbol_count(self):
		if 4 in self.dyn:  # DT_HASH: the number of chains is the number of symbols
			return struct.unpack_from("<II", self.b, self.place(self.dyn[4]))[1]
		if 0x6ffffef5 not in self.dyn:
			return 0
		o = self.place(self.dyn[0x6ffffef5])  # DT_GNU_HASH: the last chain ends at the last symbol
		n_buckets, first, n_bloom, _ = struct.unpack_from("<4I", self.b, o)
		buckets = o + 16 + n_bloom * (self.bits // 8)
		last = max(struct.unpack_from(f"<{n_buckets}I", self.b, buckets), default=0)
		if last < first:
			return first
		while not struct.unpack_from("<I", self.b, buckets + 4 * n_buckets + 4 * (last - first))[0] & 1:
			last += 1
		return last + 1

	def symbols(self):
		"""Global and weak symbols of the dynamic table."""
		if 6 not in self.dyn or 5 not in self.dyn:
			return []
		n = self._symbol_count()
		names = self.place(self.dyn[5])
		wide = self.bits == 64
		buckets_at = self.place(self.dyn[6], n * (24 if wide else 16)) if n else 0
		listing = []
		for i in range(1, n):
			if wide:
				name, info, _, offs, val, gr = struct.unpack_from("<IBBHQQ", self.b, buckets_at + 24 * i)
			else:
				name, val, gr, info, _, offs = struct.unpack_from("<IIIBBH", self.b, buckets_at + 16 * i)
			if name and info >> 4:
				listing.append(Symbol(self.text(names + name), offs != 0, info >> 4 == 2, info & 15, val, gr))
		return listing

	@property
	def alignment(self):
		return max((s[6] for s in self.parts(PT_LOAD)), default=0)

	@property
	def not_identical(self):
		"""True if offset and address of a segment differ within a 4 KiB page. No loader can map that."""
		return any((s[2] - s[3]) % 4096 for s in self.parts(PT_LOAD))

	def pages(self, writable=None, large=4096):
		"""Bytes of memory the segments take in whole pages, each page counted once."""
		used = set()
		for _, fl, _, va, _, ms, _ in self.parts(PT_LOAD):
			if ms and (writable is None or bool(fl & 2) == writable):
				used.update(range(va // large, (va + ms + large - 1) // large))
		return len(used) * large

	def sections(self):
		"""[(name, type, flags, address, file offset, size)], empty for a file without section headers."""
		if not self.sh or not self.sh_count:
			return []
		listing = []
		f = "<IIQQQQIIQQ" if self.bits == 64 else "<10I"
		for i in range(self.sh_count):
			listing.append(struct.unpack_from(f, self.b, self.sh + i * self.sh_large)[:6])
		if self.sh_names >= len(listing):
			return []
		names = listing[self.sh_names][4]
		return [(self.text(names + n), t, fl, va, off, gr) for n, t, fl, va, off, gr in listing]

	def code(self):
		"""[(file offset, address, size)] of what is executed: the executable sections, or the segments without them."""
		s = [(off, va, gr) for _, t, fl, va, off, gr in self.sections() if t == 1 and fl & 4 and gr]
		return s or [(off, va, fs) for _, fl, off, va, fs, _, _ in self.parts(PT_LOAD) if fl & 1]

	def named_libraries(self):
		"""Names of libraries in the constant data that are not linked: candidates for dlopen()."""
		linked = set(self.needs) | {self.soname}
		names = {}
		dyn = self.dyn.get(5)
		lo = self.place(dyn) if dyn is not None else -1
		hi = lo + self.dyn.get(10, 0)
		for t, fl, off, _, fs, _, _ in self.segments:
			if t != PT_LOAD or fl & 2:
				continue
			for m in _LIB.finditer(self.b, off, off + fs):
				if lo <= m.start() < hi:
					continue  # the names of linked libraries and symbols
				n = m[2].decode("ascii")
				if n not in linked:
					names.setdefault(n, set()).add((m[1] or b"").decode("ascii"))
		return names
