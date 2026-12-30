# SPDX-License-Identifier: GPL-2.0-or-later
# Reads ext4 and EROFS images without mounting them and without root: tree, attributes, contents.
# Project maintainer: EreCore (Dean Schroeder)
#
#   with open_it(path) as fs:                  finds out which file system it is
#       for path, k in walk_tree(fs): ...     every name with its inode (Inode)
#       for start, data in fs.chunks(k): ...   contents piece by piece, holes are left out
#
# An image is untrusted data. Every number is checked against the image before it is used, and
# anything this reader does not know ends with an error. It never guesses and never skips.
import ctypes
import ctypes.util
import mmap
import os
import stat
import struct
import zlib

ZEROS = bytes(65536)


class Failure(Exception):
	pass


class Inode:
	"""One inode. xattrs: {full name as str: value as bytes}, sorted by name."""
	__slots__ = ("nr", "mode", "uid", "gid", "n_bytes", "mtime", "mtime_ns", "nlink", "rdev", "xattrs", "position")

	def __init__(self, **k):
		for n in self.__slots__:
			setattr(self, n, k.get(n))

	@property
	def which(self):
		return {stat.S_IFREG: "f", stat.S_IFDIR: "d", stat.S_IFLNK: "l", stat.S_IFCHR: "c", stat.S_IFBLK: "b",
		        stat.S_IFIFO: "p", stat.S_IFSOCK: "s"}.get(stat.S_IFMT(self.mode), "?")

	@property
	def rights(self):
		return stat.S_IMODE(self.mode)


class Image:
	"""Bytes of an image: a file, a range of a file or a buffer."""

	def __init__(self, source, offs=0, n=None):
		self._map = None
		if isinstance(source, (bytes, bytearray, memoryview)):
			raw = memoryview(source)
		else:
			with open(source, "rb") as f:
				self._map = mmap.mmap(f.fileno(), 0, prot=mmap.PROT_READ)
			raw = memoryview(self._map)
		n = len(raw) - offs if n is None else n
		if offs < 0 or n < 0 or offs + n > len(raw):
			raise Failure("range behind the end of the file")
		self._raw = raw
		self.b = raw[offs:offs + n]
		self.n = n

	def parse(self, offs, n):
		if offs < 0 or n < 0 or offs + n > self.n:
			raise Failure(f"access to {offs}+{n} behind the end of the image ({self.n})")
		return self.b[offs:offs + n]

	def number(self, shape, offs):
		return struct.unpack(shape, self.parse(offs, struct.calcsize(shape)))

	def close(self):
		self.b.release()
		self._raw.release()
		if self._map is not None:
			self._map.close()
			self._map = None


class Filesystem:
	def __init__(self, image):
		self.a = image
		self._inode = {}

	def __enter__(self):
		return self

	def __exit__(self, *_):
		self._inode.clear()
		self.a.close()

	def inode(self, nr):
		k = self._inode.get(nr)
		if k is None:
			k = self._inode[nr] = self._read_inode(nr)
		return k

	def contents(self, k):
		"""Whole contents, for links, folders and small files."""
		b = bytearray(k.n_bytes)
		for offs, d in self.chunks(k):
			b[offs:offs + len(d)] = d
		if len(b) != k.n_bytes:
			raise Failure(f"inode {k.nr}: contents are longer than the size")
		return bytes(b)


# --- ext4 ---------------------------------------------------------------------------------------

E4_INC = {0x2: "filetype", 0x4: "recover", 0x8: "journal_dev", 0x10: "meta_bg", 0x40: "extents", 0x80: "64bit", 0x100: "mmp",
          0x200: "flex_bg", 0x400: "ea_inode", 0x1000: "dirdata", 0x2000: "csum_seed", 0x4000: "largedir", 0x8000: "inline_data",
          0x10000: "encrypt", 0x20000: "casefold"}
E4_INC_OK = 0x2 | 0x40 | 0x80 | 0x200 | 0x2000 | 0x4000 | 0x8000 | 0x20000
E4_XATTR = {1: "user.", 2: "system.posix_acl_access", 3: "system.posix_acl_default", 4: "trusted.", 6: "security.", 7: "system.",
            8: "system.richacl"}
E4_FL_ENCRYPT, E4_FL_EXTENTS, E4_FL_EA_INODE, E4_FL_INLINE = 0x800, 0x80000, 0x200000, 0x10000000


class Ext4(Filesystem):
	name = "ext4"

	def __init__(self, image):
		super().__init__(image)
		z = lambda shape, offs: image.number(shape, 1024 + offs)
		if z("<H", 56)[0] != 0xef53:
			raise Failure("no ext4")
		self.n_inode, n_lo, _, self.free, _, first, log, = z("<7I", 0)
		self.block = 1024 << log
		per_group, _, self.inodes_per_group = z("<3I", 32)
		self.large, = z("<H", 88)
		self.compat, inc, self.ro = z("<3I", 92)
		self.inc = inc
		foreign = inc & ~E4_INC_OK
		if foreign:
			raise Failure("ext4 mit " + ", ".join(E4_INC.get(1 << i, hex(1 << i)) for i in range(32) if foreign >> i & 1))
		if log > 2 or per_group == 0 or self.inodes_per_group == 0 or self.large < 128:
			raise Failure("superblock is unusable")
		wide = inc & 0x80
		self.n_blocks = n_lo | (z("<I", 0x150)[0] << 32 if wide else 0)
		if self.n_blocks * self.block > image.n:
			raise Failure(f"the file system ({self.n_blocks * self.block}) is larger than the image ({image.n})")
		n_desc = z("<H", 0xfe)[0] if wide else 32
		self.label = bytes(image.parse(1024 + 120, 16)).rstrip(b"\0").decode("ascii", "replace")
		self.mounted = bytes(image.parse(1024 + 136, 64)).split(b"\0")[0].decode("ascii", "replace")
		self.uuid = bytes(image.parse(1024 + 104, 16)).hex()
		self.tables = []
		for g in range((self.n_blocks - first + per_group - 1) // per_group):
			offs = (first + 1) * self.block + g * n_desc
			t, = image.number("<I", offs + 8)
			if n_desc >= 64:
				t |= image.number("<I", offs + 0x28)[0] << 32
			self.tables.append(t)
		self.root = 2
		self.features = f"compat={self.compat:#x} incompat={inc:#x} ro_compat={self.ro:#x} block={self.block} inode={self.large}"

	def _read_inode(self, nr):
		if not 1 <= nr <= self.n_inode:
			raise Failure(f"there is no inode {nr}")
		g, i = divmod(nr - 1, self.inodes_per_group)
		b = self.a.parse(self.tables[g] * self.block + i * self.large, self.large)
		mode, uid, g_lo, _, _, mtime, _, gid, nlink, _, flags = struct.unpack_from("<HHIIIIIHHII", b, 0)
		acl, g_hi = struct.unpack_from("<II", b, 0x68)
		acl_hi, uid_hi, gid_hi = struct.unpack_from("<HHH", b, 0x76)
		if not nlink or not mode:
			raise Failure(f"inode {nr} is empty, but it is in a directory")
		if flags & (E4_FL_ENCRYPT | E4_FL_EA_INODE):
			raise Failure(f"inode {nr}: encrypted, or an attribute inode")
		ns = 0
		extra = struct.unpack_from("<H", b, 0x80)[0] if self.large > 128 else 0
		if 128 + extra > self.large:
			raise Failure(f"inode {nr}: extra area is too large")
		if mtime >> 31:
			mtime -= 1 << 32
		if extra >= 0x8c - 0x80:
			x, = struct.unpack_from("<I", b, 0x88)
			ns = x >> 2
			mtime += (x & 3) << 32
		attr = {}
		if self.large - 128 - extra >= 4 and extra and struct.unpack_from("<I", b, 128 + extra)[0] == 0xea020000:
			self._xattrs(attr, nr, b[128 + extra + 4:], 0, 0)
		if acl or acl_hi:
			block = self.a.parse((acl | acl_hi << 32) * self.block, self.block)
			if struct.unpack_from("<I", block, 0)[0] != 0xea020000 or struct.unpack_from("<I", block, 8)[0] != 1:
				raise Failure(f"inode {nr}: block of attributes is unusable")
			self._xattrs(attr, nr, block, 32, 0)
		inline = attr.pop("system.data", None)
		position = (flags, bytes(b[0x28:0x28 + 60]), inline)
		rdev = None
		if stat.S_ISCHR(mode) or stat.S_ISBLK(mode):
			old, fresh = struct.unpack_from("<II", b, 0x28)
			rdev = (old >> 8 & 0xff, old & 0xff) if old else (fresh >> 8 & 0xfff, fresh & 0xff | fresh >> 12 & 0xfff00)
		return Inode(nr=nr, mode=mode, uid=uid | uid_hi << 16, gid=gid | gid_hi << 16, n_bytes=g_lo | g_hi << 32, mtime=mtime,
		              mtime_ns=ns, nlink=nlink, rdev=rdev, xattrs=dict(sorted(attr.items())), position=position)

	def _xattrs(self, attr, nr, b, i, base):
		while True:
			if i + 4 > len(b):
				raise Failure(f"inode {nr}: attributes without an end")
			if b[i:i + 4] == b"\0\0\0\0":
				return
			if i + 16 > len(b):
				raise Failure(f"inode {nr}: attribute cut off")
			n_name, which, offs, inum, n, _ = struct.unpack_from("<BBHIII", b, i)
			if which not in E4_XATTR or inum or base + offs + n > len(b) or i + 16 + n_name > len(b):
				raise Failure(f"inode {nr}: attribute is unusable (kind {which}, inode {inum})")
			name = E4_XATTR[which] + bytes(b[i + 16:i + 16 + n_name]).decode("ascii")
			if name in attr:
				raise Failure(f"inode {nr}: attribute {name} is there twice")
			attr[name] = bytes(b[base + offs:base + offs + n])
			i += 16 + (n_name + 3 & ~3)

	def _extents(self, nr, b, depth=None):
		"""Leaves of the extent tree in order: (first block of the file, count, first block of the image or None)."""
		magic, n, _, t = struct.unpack_from("<4H", b, 0)
		if magic != 0xf30a or 12 + 12 * n > len(b) or t > 5 or (depth is not None and t != depth):
			raise Failure(f"inode {nr}: extent tree is unusable")
		for i in range(n):
			o = 12 + 12 * i
			if t:
				_, lo, hi = struct.unpack_from("<IIH", b, o)
				yield from self._extents(nr, self.a.parse((lo | hi << 32) * self.block, self.block), t - 1)
			else:
				first, n_bl, hi, lo = struct.unpack_from("<IHHI", b, o)
				# a length above 32768 marks blocks that are reserved but were never written: they read as zeros
				yield (first, n_bl, lo | hi << 32) if n_bl <= 32768 else (first, n_bl - 32768, None)

	def chunks(self, k):
		flags, field, inline = k.position
		if flags & E4_FL_INLINE:
			b = field + (inline or b"")
			if k.n_bytes > len(b):
				raise Failure(f"inode {k.nr}: contents in the inode are too short")
			if k.n_bytes:
				yield 0, b[:k.n_bytes]
			return
		if k.which == "l" and k.n_bytes < 60 and not flags & E4_FL_EXTENTS:
			yield 0, field[:k.n_bytes]
			return
		if not k.n_bytes:
			return
		if not flags & E4_FL_EXTENTS:
			raise Failure(f"inode {k.nr}: old block table instead of extents")
		state = 0
		for first, n, dest in self._extents(k.nr, field):
			if first < state:
				raise Failure(f"inode {k.nr}: extents overlap")
			state = first + n
			offs = first * self.block
			if dest is None or offs >= k.n_bytes:
				continue
			yield offs, self.a.parse(dest * self.block, min(n * self.block, k.n_bytes - offs))

	def entries(self, k):
		b = self.contents(k)
		if len(b) % self.block:
			raise Failure(f"directory {k.nr}: size {len(b)}")
		for offs in range(0, len(b), self.block):
			i, stop = offs, offs + self.block
			while i < stop:
				nr, length, n = struct.unpack_from("<IHB", b, i)
				if length < 8 or length % 4 or i + length > stop or n + 8 > length:
					raise Failure(f"directory {k.nr}: entry at {i} is unusable")
				if nr:
					yield b[i + 8:i + 8 + n], nr
				i += length


# --- EROFS --------------------------------------------------------------------------------------

ER_INC_OK = 0x1 | 0x2 | 0x4 | 0x8 | 0x10 | 0x20 | 0x40
ER_XATTR = {1: "user.", 2: "system.posix_acl_access", 3: "system.posix_acl_default", 4: "trusted.", 6: "security."}
ER_PLAIN, ER_FULL, ER_INLINE, ER_COMPACT, ER_CHUNK = range(5)
Z_PLAIN, Z_HEAD1, Z_NONHEAD, Z_HEAD2 = range(4)
Z_LZ4, Z_SHIFTED, Z_INTERLACED, Z_FRAGMENT = 0, 16, 17, 18  # from 16 on our own numbers, the format has 4 bits
Z_PLAIN_KIND = (Z_SHIFTED, Z_INTERLACED)
Z_CBLKCNT = 1 << 11
ADV_2B, ADV_BIG1, ADV_BIG2, ADV_IDATA, ADV_INTERLACED, ADV_FRAGMENT = 1, 2, 4, 8, 16, 32


def _lz4():
	name = ctypes.util.find_library("lz4") or "liblz4.so.1"
	try:
		lib = ctypes.CDLL(name)
	except OSError as e:
		raise Failure(f"liblz4 is missing: {e}") from None
	for f in (lib.LZ4_decompress_safe, lib.LZ4_decompress_safe_partial):
		f.restype = ctypes.c_int
	return lib


class Erofs(Filesystem):
	name = "erofs"
	_lib = None
	_package = None  # contents of the packed inode, read once

	def __init__(self, image):
		super().__init__(image)
		(magic, total, compat, bits, slots, root, self.n_inode, self.time_, self.ns, bl, self.meta, self.xattr) = image.number(
			"<IIIBBHQQIIII", 1024)
		if magic != 0xe0f5e1e2:
			raise Failure("no EROFS")
		self.label = bytes(image.parse(1024 + 64, 16)).rstrip(b"\0").decode("ascii", "replace")
		self.mounted = ""
		self.uuid = bytes(image.parse(1024 + 48, 16)).hex()
		inc, algos, devices, _, dirbits, self.n_prefix, self.prefix_start, self.packed = image.number("<IHHHBBIQ", 1024 + 80)
		if inc & ~ER_INC_OK:
			raise Failure(f"EROFS with unknown features {inc & ~ER_INC_OK:#x}")
		if devices or dirbits or not 9 <= bits <= 16:
			raise Failure("EROFS with more devices or an unusual block size")
		self.inc, self.compat, self.bits, self.block, self.root = inc, compat, bits, 1 << bits, root
		if bl << bits > image.n:
			raise Failure("the file system is larger than the image")
		if compat & 1 and self._crc(total, 128 + slots * 16) != total:
			raise Failure("the checksum of the superblock is wrong")
		# with COMPR_CFGS the field is a bitmap of algorithms, before that it was the LZ4 window
		self.algos = algos if inc & 2 else 1
		self.features = f"compat={compat:#x} incompat={inc:#x} algorithms={self.algos:#x} block={self.block}"
		self.prefixes = self._prefixes()

	def _crc(self, total, n):
		"""CRC32C over the first block from the superblock on, with its own field as zero."""
		b = bytearray(self.a.parse(1024, self.block - 1024 if self.block > 1024 else self.block))
		b[4:8] = b"\0\0\0\0"
		c = 0xffffffff
		buckets_at = []
		for i in range(256):
			x = i
			for _ in range(8):
				x = x >> 1 ^ (0x82f63b78 if x & 1 else 0)
			buckets_at.append(x)
		for x in b:
			c = c >> 8 ^ buckets_at[(c ^ x) & 255]
		return c

	def _prefixes(self):
		"""Long xattr name prefixes: 2 bytes length, base index, infix; aligned to 4 bytes."""
		listing = []
		if not self.inc & 0x40 or not self.n_prefix:
			return listing
		pos = self.prefix_start * 4
		# they lie in the packed inode if there is one, except with PLAIN_XATTR_PFX
		k = self.inode(self.packed) if self.packed and not self.compat & 0x10 else None
		b = self.contents(k) if k else self.a.b
		for _ in range(self.n_prefix):
			n, = struct.unpack_from("<H", b, pos)
			if n < 1 or pos + 2 + n > len(b):
				raise Failure("attribute prefix is unusable")
			which = b[pos + 2]
			if which not in ER_XATTR:
				raise Failure(f"attribute prefix of type {which}")
			listing.append(ER_XATTR[which] + bytes(b[pos + 3:pos + 2 + n]).decode("ascii"))
			pos = pos + 2 + n + 3 & ~3
		return listing

	def _read_inode(self, nr):
		offs = (self.meta << self.bits) + nr * 32
		shape, n_x, mode = self.a.number("<HHH", offs)
		which = shape >> 1 & 7
		if shape >> 5 or which > ER_CHUNK or nr >> 48:
			raise Failure(f"inode {nr}: unknown format {shape:#x}")
		if shape & 1:
			nlink0, n_bytes, u, ino, uid, gid, mtime, ns, nlink = self.a.number("<HQIIIIQII", offs + 6)
			head = 64
		else:
			nlink, n_bytes, dt, u, ino, uid, gid, _ = self.a.number("<HIIIIHHI", offs + 6)
			if shape >> 4 & 1 and not stat.S_ISDIR(mode):
				nlink = 1
			# compact inodes hold the time as a difference to the one in the superblock (0 in older images)
			mtime, ns, head = self.time_ + dt, self.ns, 32
		attr = {}
		n_attr = 12 + 4 * (n_x - 1) if n_x else 0
		if n_x:
			self._xattrs(attr, nr, offs + head, n_attr)
		rdev = None
		if stat.S_ISCHR(mode) or stat.S_ISBLK(mode):
			rdev = (u >> 8 & 0xfff, u & 0xff | u >> 12 & 0xfff00)
		return Inode(nr=nr, mode=mode, uid=uid, gid=gid, n_bytes=n_bytes, mtime=mtime, mtime_ns=ns, nlink=nlink, rdev=rdev,
		              xattrs=dict(sorted(attr.items())), position=(which, u, offs + head + n_attr))

	def _xattrs(self, attr, nr, offs, n):
		b = self.a.parse(offs, n)
		shared = b[4]
		if 12 + 4 * shared > n:
			raise Failure(f"inode {nr}: head of the attributes is unusable")
		for i in range(shared):
			pos = (self.xattr << self.bits) + 4 * struct.unpack_from("<I", b, 12 + 4 * i)[0]
			n_name, _, n_value = self.a.number("<BBH", pos)
			self._xattr(attr, nr, self.a.parse(pos, 4 + n_name + n_value), 0)
		i = 12 + 4 * shared
		while i + 4 <= n:
			if b[i:i + 4] == b"\0\0\0\0":
				# the area may be padded with zeros
				if any(b[i:]):
					raise Failure(f"inode {nr}: attributes with a gap")
				return
			i = self._xattr(attr, nr, b, i)

	def _xattr(self, attr, nr, b, i):
		n_name, which, n_value = struct.unpack_from("<BBH", b, i)
		if i + 4 + n_name + n_value > len(b):
			raise Failure(f"inode {nr}: attribute cut off")
		if which & 0x80:
			if (which & 0x7f) >= len(self.prefixes):
				raise Failure(f"inode {nr}: attribute with an unknown prefix")
			head_part = self.prefixes[which & 0x7f]
		elif which in ER_XATTR:
			head_part = ER_XATTR[which]
		else:
			raise Failure(f"inode {nr}: attribute of kind {which}")
		name = head_part + bytes(b[i + 4:i + 4 + n_name]).decode("ascii")
		if name in attr:
			raise Failure(f"inode {nr}: attribute {name} is there twice")
		attr[name] = bytes(b[i + 4 + n_name:i + 4 + n_name + n_value])
		return i + (4 + n_name + n_value + 3 & ~3)

	def chunks(self, k):
		which, u, offs = k.position
		if not k.n_bytes:
			return
		if which == ER_PLAIN:
			yield 0, self.a.parse(u << self.bits, k.n_bytes)
		elif which == ER_INLINE:
			# the last, partial block lies behind the inode, inside the same block
			whole = k.n_bytes >> self.bits << self.bits
			rest = k.n_bytes - whole
			if whole:
				yield 0, self.a.parse(u << self.bits, whole)
			if rest:
				if (offs & self.block - 1) + rest > self.block:
					raise Failure(f"inode {k.nr}: contents in the inode reach over a block")
				yield whole, self.a.parse(offs, rest)
		elif which == ER_CHUNK:
			yield from self._chunks(k, u, offs)
		else:
			yield from self._z_chunks(k)

	def _chunks(self, k, u, offs):
		shape = u & 0xffff
		if shape & ~0x3f:
			raise Failure(f"inode {k.nr}: Chunk-Format {shape:#x}")
		bits = self.bits + (shape & 0x1f)
		if shape & 0x20:
			offs = offs + 7 & ~7
		for i in range(k.n_bytes + (1 << bits) - 1 >> bits):
			if shape & 0x20:
				hi, device, dest = self.a.number("<HHI", offs + 8 * i)
				if dest != 0xffffffff and (device or hi):
					raise Failure(f"inode {k.nr}: chunk on another device")
			else:
				dest, = self.a.number("<I", offs + 4 * i)
			if dest != 0xffffffff:
				yield i << bits, self.a.parse(dest << self.bits, min(1 << bits, k.n_bytes - (i << bits)))

	# Compressed files. Every logical cluster (one block) has an index: HEAD or PLAIN starts a new
	# extent at some offset inside it, NONHEAD belongs to the extent before. The indexes come in two
	# forms, 8 bytes each or packed. From them one pass makes the list of extents.

	def _z_indexes_full(self, k, offs, n):
		"""8-byte form. Yields (type, offset, block, compressed blocks or None, partial); last comes the end of the table."""
		b = self.a.parse(offs + 8, 8 * n)
		for i in range(n):
			adv, ofs, d0, _ = struct.unpack_from("<4H", b, 8 * i)
			if adv & 3 == Z_NONHEAD:
				yield Z_NONHEAD, 0, None, d0 & ~Z_CBLKCNT if d0 & Z_CBLKCNT else None, False
			else:
				yield adv & 3, ofs, struct.unpack_from("<I", b, 8 * i + 4)[0], None, bool(adv >> 15)
		yield offs + 8 + 8 * n

	def _z_indexes_compact(self, k, offs, n, advise):
		"""Packed form: 2 indexes in 8 bytes, or 16 in 32. Each group ends with one block address."""
		large = advise & (ADV_BIG1 | ADV_BIG2)
		head_part = (32 - offs % 32) // 4 & 7  # 4-byte entries up to a 32-byte boundary, then the 2-byte ones
		compact = n - head_part & ~15 if advise & ADV_2B and head_part < n else 0
		if compact and self.bits > 12:
			raise Failure(f"inode {k.nr}: tight indexes with blocks above 4 KiB")
		lobits = max(self.bits, 12)
		i = 0
		while i < n:
			per, width = (16, 32) if head_part <= i < head_part + compact else (2, 8)
			w = int.from_bytes(self.a.parse(offs, width), "little")
			base = w >> width * 8 - 32
			step = (width * 8 - 32) // per
			group = [(w >> step * j + lobits & 3, w >> step * j & (1 << lobits) - 1) for j in range(per)]
			for j in range(min(per, n - i)):
				t, lo = group[j]
				if t != Z_NONHEAD:
					yield t, lo, base + self._z_before(k, group, j, large), None, False
				elif lo & Z_CBLKCNT and not large:
					raise Failure(f"inode {k.nr}: number of blocks without big pcluster")
				else:
					yield t, 0, None, lo & ~Z_CBLKCNT if lo & Z_CBLKCNT else None, False
			i += per
			offs += width
		yield offs

	def _z_before(self, k, group, i, large):
		"""Blocks of the extents that start in the group before entry i. Walks backwards like the kernel (zmap.c)."""
		n = 0 if large else 1
		while i > 0:
			i -= 1
			t, lo = group[i]
			if t != Z_NONHEAD:
				n += 1
			elif not large:
				i -= lo
				n += i >= 0
			elif lo & Z_CBLKCNT:
				i -= 1
				n += lo & ~Z_CBLKCNT
			elif lo <= 1:
				raise Failure(f"inode {k.nr}: indexes contradict each other")
			else:
				i -= lo - 2
		return n

	def _extents(self, k):
		"""[(offset in the file, length, kind, offset in the image, encoded length, partial)] without gaps."""
		which, _, offs = k.position
		offs = offs + 7 & ~7
		head = self.a.parse(offs, 8)
		word, = struct.unpack("<Q", head)
		if word >> 63:  # the whole file is a piece of the packed inode
			return [(0, k.n_bytes, Z_FRAGMENT, word ^ 1 << 63, k.n_bytes, False)]
		ask, advise, algo, cb = struct.unpack("<IHBB", head)
		if which == ER_FULL and advise & 1:
			raise Failure(f"inode {k.nr}: extent table (48-bit EROFS), this reader does not know that")
		if advise & ~0x3f or cb:
			raise Failure(f"inode {k.nr}: unknown head of the compression {advise:#x}/{cb:#x}")
		if advise & (ADV_BIG1 | ADV_BIG2) and not self.inc & 2:
			raise Failure(f"inode {k.nr}: big pcluster without the feature in the superblock")
		if which == ER_COMPACT and bool(advise & ADV_BIG1) != bool(advise & ADV_BIG2):
			raise Failure(f"inode {k.nr}: big pcluster differs")
		n = k.n_bytes + self.block - 1 >> self.bits
		buckets_at = self._z_indexes_full(k, offs + 8, n) if which == ER_FULL else self._z_indexes_compact(k, offs + 8, n, advise)
		heads = []  # [offset in the file, type, block, encoded blocks, partial]
		last = -1  # cluster of the last head
		stop = None
		for i, e in enumerate(buckets_at):
			if i == n:
				stop = e
				break
			t, ofs, blk, cblk, part = e
			if t != Z_NONHEAD:
				la = i << self.bits | ofs
				if ofs >= self.block or (heads and la <= heads[-1][0]) or (not heads and la):
					raise Failure(f"inode {k.nr}: extents in the wrong order")
				heads.append([la, t, blk, 1, part])
				last = i
			elif not heads:
				raise Failure(f"inode {k.nr}: the first extent is missing")
			elif i == last + 1 and cblk is not None and advise & (ADV_BIG1 if heads[-1][1] == Z_HEAD1 else ADV_BIG2):
				if not cblk:
					raise Failure(f"inode {k.nr}: extent without blocks")
				heads[-1][3] = cblk
		if heads[-1][0] >= k.n_bytes:
			heads.pop()  # an index may start an extent behind the end of the file; it holds nothing
		listing = []
		for i, (la, t, blk, blocks, part) in enumerate(heads):
			is_last = i == len(heads) - 1
			length = (k.n_bytes if is_last else heads[i + 1][0]) - la
			kind_z = Z_PLAIN_KIND[bool(advise & ADV_INTERLACED)] if t == Z_PLAIN else algo & 15 if t == Z_HEAD1 else algo >> 4
			pa, plen = blk << self.bits, blocks << self.bits
			if is_last and advise & ADV_FRAGMENT:
				kind_z, pa, plen = Z_FRAGMENT, ask | (blk << 32 if which == ER_FULL else 0), length
			elif is_last and advise & ADV_IDATA and ask >> 16:
				pa, plen = stop, ask >> 16
				if (pa & self.block - 1) + plen > self.block:
					raise Failure(f"inode {k.nr}: the end in the inode reaches over a block")
			if plen > 1 << 20 and kind_z != Z_FRAGMENT or length > 12 << 20 and kind_z != Z_FRAGMENT:
				raise Failure(f"inode {k.nr}: extent is larger than the format allows")
			listing.append((la, length, kind_z, pa, plen, part))
		return listing

	def _z_chunks(self, k):
		for la, n, which, pa, plen, part in self._extents(k):
			if which == Z_FRAGMENT:
				if self._package is None:
					if not self.packed:
						raise Failure(f"inode {k.nr}: fragment without a packed inode")
					self._package = self.contents(self.inode(self.packed))
				d = self._package[pa:pa + n]
			else:
				d = self._unpack(k, la, n, which, self.a.parse(pa, plen), pa, part)
			if len(d) != n:
				raise Failure(f"inode {k.nr}: extent at {la} has {len(d)} instead of {n} bytes")
			yield la, d

	def _unpack(self, k, la, n, which, stdin_text, pa, part):
		if which in Z_PLAIN_KIND:
			if n > len(stdin_text):
				raise Failure(f"inode {k.nr}: extent without compression is too short")
			if which == Z_SHIFTED:
				return stdin_text[:n]
			# interlaced: every byte keeps its place inside the block, so the start lies at the end of the cluster
			head_part = self.block - (la & self.block - 1)
			o = len(stdin_text) - head_part
			head_part = min(head_part, n)
			return bytes(stdin_text[o:o + head_part]) + bytes(stdin_text[:n - head_part])
		if which != Z_LZ4 or not self.algos >> which & 1:
			raise Failure(f"inode {k.nr}: compression of type {which} is not supported")
		if Erofs._lib is None:
			Erofs._lib = _lz4()
		b = bytes(stdin_text)
		fixed = self.inc & 1
		if fixed:
			# the encoder fills up in front, so that the end of the data is exact
			room_left = min(len(b), self.block - (pa & self.block - 1))
			empty = room_left - len(b[:room_left].lstrip(b"\0"))
			if empty == room_left:
				raise Failure(f"inode {k.nr}: extent at {la} is empty")
			b = b[empty:]
		out = ctypes.create_string_buffer(n)
		if part or not fixed:
			r = Erofs._lib.LZ4_decompress_safe_partial(b, out, len(b), n, n)
		else:
			r = Erofs._lib.LZ4_decompress_safe(b, out, len(b), n)
		if r != n:
			raise Failure(f"inode {k.nr}: LZ4 gives {r} instead of {n} bytes at {la}")
		return memoryview(out)

	def entries(self, k):
		b = self.contents(k)
		for offs in range(0, len(b), self.block):
			d = b[offs:offs + self.block]
			first = struct.unpack_from("<QH", d, 0)[1] if len(d) >= 12 else 0
			if first < 12 or first % 12 or first >= len(d):
				raise Failure(f"directory {k.nr}: block at {offs} is unusable")
			names = [struct.unpack_from("<QH", d, o) for o in range(0, first, 12)]
			for i, (nr, o) in enumerate(names):
				end = names[i + 1][1] if i + 1 < len(names) else len(d)
				if not first <= o < end <= len(d):
					raise Failure(f"directory {k.nr}: name outside of the block")
				name = d[o:end]
				yield name.split(b"\0")[0] if i + 1 == len(names) else name, nr


# --- both ---------------------------------------------------------------------------------------

def open_it(source, offs=0, n=None):
	"""Opens an image (file, range of a file, or bytes) as the file system it holds."""
	a = Image(source, offs, n)
	try:
		if a.n >= 2048 and a.number("<I", 1024)[0] == 0xe0f5e1e2:
			return Erofs(a)
		if a.n >= 2048 and a.number("<H", 1024 + 56)[0] == 0xef53:
			return Ext4(a)
		raise Failure("neither ext4 nor EROFS")
	except Exception:
		a.close()
		raise


def walk_tree(fs):
	"""Yields (path as bytes, inode) from the root down, folders before their contents, names sorted."""
	seen = set()

	def folder(where, k, parent):
		if k.nr in seen:
			raise Failure(f"directory {k.nr} is attached twice")
		seen.add(k.nr)
		names = {}
		for name, nr in fs.entries(k):
			if name in names:
				raise Failure(f"{where!r}: name {name!r} is there twice")
			names[name] = nr
		if names.pop(b".", k.nr) != k.nr or names.pop(b"..", parent) != parent:
			raise Failure(f"{where!r}: . or .. point somewhere else")
		for name in sorted(names):
			if not name or len(name) > 255 or b"/" in name or b"\0" in name:
				raise Failure(f"{where!r}: name {name!r} is not allowed")
			kind = fs.inode(names[name])
			whole = (b"" if where == b"/" else where) + b"/" + name
			if len(whole) > 4000:
				raise Failure("path too long")
			if kind.which == "?":
				raise Failure(f"{whole!r}: kind of file {kind.mode:#o}")
			yield whole, kind
			if kind.which == "d":
				yield from folder(whole, kind, k.nr)

	w = fs.inode(fs.root)
	if w.which != "d":
		raise Failure("The root is not a directory")
	yield b"/", w
	yield from folder(b"/", w, w.nr)
