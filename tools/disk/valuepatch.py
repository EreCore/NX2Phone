#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: GPL-2.0-or-later
# Sets framework defaults and the device service array in the package resources.
# Project maintainer: EreCore (Dean Schroeder)
#   valuepatch.py <APK> <target> integer/<name>=<number> bool/<name>=true|false ...
#
# Update resource values in place. The service array additionally extends the string pool.
# The package manager does not check the signature of apps on the read-only disk.
import struct
import sys
import zipfile
import zlib

STRING_POOL, TABLE, PACKAGE, TYPE = 0x0001, 0x0002, 0x0200, 0x0201


def words(b, o):
	"""the strings of a pool"""
	_, head, _, n, _, which, offs, _ = struct.unpack_from("<HHIIIIII", b, o)
	r = []
	for i in range(n):
		p = o + offs + struct.unpack_from("<I", b, o + head + 4 * i)[0]
		if which & 0x100:             # UTF-8: length in characters, then in bytes
			for _ in range(2):
				l = b[p]
				p += 1
				if l & 0x80:
					l = (l & 0x7f) << 8 | b[p]
					p += 1
			r.append(bytes(b[p:p + l]).decode("utf-8", "replace"))
		else:
			l = struct.unpack_from("<H", b, p)[0]
			p += 2
			if l & 0x8000:
				l = (l & 0x7fff) << 16 | struct.unpack_from("<H", b, p)[0]
				p += 2
			r.append(bytes(b[p:p + 2 * l]).decode("utf-16-le", "replace"))
	return r


def replace_word(b, o, i, fresh):
	"""string i of the pool at o; a shorter one gets blanks at its end, so that nothing moves"""
	_, head, _, _, _, which, offs, _ = struct.unpack_from("<HHIIIIII", b, o)
	p = o + offs + struct.unpack_from("<I", b, o + head + 4 * i)[0]
	if not which & 0x100:
		raise SystemExit("the texts are not stored in UTF-8")
	for _ in range(2):
		l = b[p]
		p += 1
		if l & 0x80:
			l = (l & 0x7f) << 8 | b[p]
			p += 1
	fresh = fresh.encode("ascii")
	if len(fresh) > l:
		raise SystemExit(f"the new text has {len(fresh)} characters, there is room for {l}")
	b[p:p + l] = fresh.ljust(l)


def device_service(b, service):
	"""Append a device-specific service to this package's empty framework array.
	The console's zygote cannot run idmap2 for a framework overlay. Keep the
	existing string IDs, resource IDs, style offsets and all app entries intact.
	"""
	u16 = lambda i: struct.unpack_from("<H", b, i)[0]
	u32 = lambda i: struct.unpack_from("<I", b, i)[0]
	def put(i, v):
		struct.pack_into("<I", b, i, v)
	pool = u16(2)
	pkg = pool + u32(pool + 4)
	n = u32(pool + 8)
	if u16(pool) != STRING_POOL or not u32(pool + 16) & 256 or u16(pkg) != PACKAGE:
		raise SystemExit("unexpected resource table")
	types = words(b, pkg + u32(pkg + 268))
	names = words(b, pkg + u32(pkg + 276))
	target = names.index("config_deviceSpecificSystemServices")
	i = pkg + u16(pkg + 2)
	match = []
	while i < pkg + u32(pkg + 4):
		if u16(i) == TYPE and types[b[i + 8] - 1] == "array":
			flags = b[i + 9]
			base = i + u32(i + 16)
			for k in range(u32(i + 12)):
				idx = i + u16(i + 2) + k * (2 if flags & 2 else 4)
				if flags & 1:
					idx += 2
				off = u16(idx) * 4 if flags & 3 else u32(idx)
				if off == (0xffff * 4 if flags & 3 else 0xffffffff):
					continue
				entry = base + off
				if u32(entry + 4) == target and u16(entry + 2) & 1:
					if u16(entry) != 16 or u32(entry + 12):
						raise SystemExit("the device services are entered already")
					match.append((i, idx, flags, base, entry))
		i += u32(i + 4)
	if len(match) != 1:
		raise SystemExit(f"device services: {len(match)} entries instead of one")
	i, idx, flags, base, entry = match[0]
	end = i + u32(i + 4)
	# A ResTable_map_entry and one array value pointing at the new string.
	value = b[entry:entry + 12] + struct.pack("<IIHBBI", 1, 0x01000000, 8, 0, 3, n)
	if flags & 3:
		struct.pack_into("<H", b, idx, (end - base) // 4)
	else:
		put(idx, end - base)
	b[end:end] = value
	put(i + 4, u32(i + 4) + len(value))
	put(pkg + 4, u32(pkg + 4) + len(value))
	start = u32(pool + 20)
	style = u32(pool + 24)
	offset = style or u32(pool + 4)
	data = service.encode("ascii")
	if len(data) >= 128:
		raise SystemExit("the name of the service is too long")
	data = bytes((len(data), len(data))) + data + bytes(1)
	data += bytes(-len(data) % 4)
	b[pool + offset:pool + offset] = data
	pos = pool + u16(pool + 2) + n * 4
	b[pos:pos] = struct.pack("<I", offset - start)
	put(pool + 4, u32(pool + 4) + len(data) + 4)
	put(pool + 8, n + 1)
	put(pool + 16, u32(pool + 16) & ~1)
	put(pool + 20, start + 4)
	if style:
		put(pool + 24, style + len(data) + 4)
	put(4, len(b))


def apply(b, wishes):
	"""wishes: {(type, name): value}. Returns how often each was found."""
	found = dict.fromkeys(wishes, 0)
	which, head, _, _ = struct.unpack_from("<HHII", b, 0)
	if which != TABLE:
		raise SystemExit("resources.arsc does not look as expected")
	o = head
	while o < len(b):
		which, head, n_bytes = struct.unpack_from("<HHI", b, o)
		if which == PACKAGE:
			types, _, names, _ = struct.unpack_from("<IIII", b, o + 12 + 256)
			tn, kn = words(b, o + types), words(b, o + names)
			i = o + head
			while i < o + n_bytes:
				a, k, g = struct.unpack_from("<HHI", b, i)
				if a == TYPE:
					nr, flag, _, n, offs = struct.unpack_from("<BBHII", b, i + 8)
					t = tn[nr - 1]
					if any(w[0] == t for w in wishes):
						for e in range(n):
							if flag & 1:       # sparse: index and offset / 4
								if 4 * e + 4 > offs - k:
									break
								p = struct.unpack_from("<HH", b, i + k + 4 * e)[1] * 4
							elif flag & 2:     # offsets of 16 bit
								p = struct.unpack_from("<H", b, i + k + 2 * e)[0]
								p = None if p == 0xffff else 4 * p
							else:
								p = struct.unpack_from("<I", b, i + k + 4 * e)[0]
								p = None if p == 0xffffffff else p
							if p is None:
								continue
							p += i + offs
							long_, sch = struct.unpack_from("<HH", b, p)
							if sch & 8:            # compact: key, type and value in eight bytes
								name, location, vtype = kn[long_], p + 4, sch >> 8
							elif sch & 1:          # a list
								continue
							else:
								name, location, vtype = kn[struct.unpack_from("<I", b, p + 4)[0]], p + long_ + 4, b[p + long_ + 3]
							if (t, name) not in wishes:
								continue
							if vtype == 3 and t == "string":
								replace_word(b, struct.unpack_from("<HH", b, 0)[1], struct.unpack_from("<I", b, location)[0], wishes[t, name])
								found[t, name] += 1
								continue
							if vtype not in (0x10, 0x11, 0x12):
								raise SystemExit(f"{t}/{name} is not a number and not a switch (type {vtype:#x})")
							struct.pack_into("<I", b, location, wishes[t, name] & 0xffffffff)
							found[t, name] += 1
				i += g
		o += n_bytes
	return found


def main():
	source, dest = sys.argv[1:3]
	wishes = {}
	service = None
	for w in sys.argv[3:]:
		name, _, val = w.partition("=")
		t, _, n = name.partition("/")
		if name == "array/config_deviceSpecificSystemServices":
			service = val
			continue
		if t not in ("integer", "bool", "string") or not n or not val:
			raise SystemExit(f"not understood: {w}")
		wishes[t, n] = {"true": 0xffffffff, "false": 0}[val] if t == "bool" else val if t == "string" else int(val)
	apk = bytearray(open(source, "rb").read())
	with zipfile.ZipFile(source) as z:
		e = z.getinfo("resources.arsc")
	if e.compress_type != zipfile.ZIP_STORED:
		raise SystemExit("resources.arsc is packed, expected unpacked")
	nl, xl = struct.unpack_from("<HH", apk, e.header_offset + 26)
	from_ = e.header_offset + 30 + nl + xl
	tab = apk[from_:from_ + e.file_size]
	for (t, n), how in apply(tab, wishes).items():
		if not how:
			raise SystemExit(f"there is no {t}/{n} in {source}")
		print(f"{t}/{n} = {wishes[t, n] if t == 'integer' else str(bool(wishes[t, n])).lower()}, {how} place(s)")
	if service:
		device_service(tab, service)
	delta = len(tab) - e.file_size
	if delta:
		if e.flag_bits & 8:
			raise SystemExit("unexpected data descriptor in the ZIP")
		struct.pack_into("<II", apk, e.header_offset + 18, len(tab), len(tab))
	apk[from_:from_ + e.file_size] = tab
	crc = zlib.crc32(tab)
	if struct.unpack_from("<I", apk, e.header_offset + 14)[0]:
		struct.pack_into("<I", apk, e.header_offset + 14, crc)
	i = apk.rindex(b"PK\5\6")
	directory = struct.unpack_from("<I", apk, i + 16)[0] + delta
	struct.pack_into("<I", apk, i + 16, directory)
	i, spots = directory, 0
	while apk[i:i + 4] == b"PK\1\2":
		nl, xl, kl = struct.unpack_from("<HHH", apk, i + 28)
		pos = struct.unpack_from("<I", apk, i + 42)[0]
		if pos > e.header_offset:
			struct.pack_into("<I", apk, i + 42, pos + delta)
		if pos == e.header_offset:
			struct.pack_into("<II", apk, i + 20, len(tab), len(tab))
			struct.pack_into("<I", apk, i + 16, crc)
			spots += 1
		i += 46 + nl + xl + kl
	if spots != 1:
		raise SystemExit("the directory of the APK is not understood")
	with open(dest, "wb") as h:
		h.write(apk)
	with zipfile.ZipFile(dest) as p:
		if p.testzip():
			raise SystemExit("the new APK is not in order")


main()
