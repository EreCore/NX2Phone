#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: GPL-2.0-or-later
# Shortens the text tables of the apps to the languages that the console knows as well.
# Project maintainer: EreCore (Dean Schroeder)
#   languages.py <source.apk> <target.apk>
#
# Each app has its texts in about 90 languages, and two invented ones for testers. A phone loads only the
# pages of it that it reads. That does not exist here: whoever opens a table gets all of it from the card into memory,
# and that of the settings was 56 MiB large.
#
# In resources.arsc each language has sections of its own (ResourceTypes.h in frameworks/base). Those of the other
# languages are dropped, and their texts with them. No entry gets another number, and everything else stays byte
# for byte: pictures, program code, the signature of the app. aapt2 could do it, too, but loses the table of the
# preliminary numbers of the system package.
import struct
import sys
import zipfile
import zlib

LANGUAGES = {"en", "de", "fr", "es", "it", "nl", "pt", "ru", "pl", "tr", "uk", "ja", "ko", "th", "zh"}   # with all countries
IDENT = b"APK Sig Block 42"
START = 300_000                                            # smaller tables are not worth it
u16, u32 = struct.Struct("<H"), struct.Struct("<I")


def parts(b, offs, end):
	while offs < end:
		which, head, length = struct.unpack_from("<HHI", b, offs)
		if length < 8 or offs + length > end:
			raise SystemExit("the table is not understood")
		yield offs, which, head, length
		offs += length


def keeps(b, k):
	"""k: where the description (ResTable_config) of a section begins"""
	language, country = b[k + 8:k + 10], b[k + 10:k + 12]
	if language == b"\0\0":
		return True
	if language[0] & 0x80 or language.decode("ascii") not in LANGUAGES:      # three letters, packed: none of ours
		return False
	return country not in (b"XA", b"XB")


def remember_texts(b, offs, uses):
	"""remembers which texts the entries of this section name"""
	head, = u16.unpack_from(b, offs + 2)
	flag = b[offs + 9]
	number, start = struct.unpack_from("<II", b, offs + 12)
	if flag & 1:                                # sparse: number and offset / 4
		places = [u16.unpack_from(b, offs + head + 4 * i + 2)[0] * 4 for i in range(number)]
	elif flag & 2:                              # short offsets, / 4
		places = [o * 4 for o in struct.unpack_from(f"<{number}H", b, offs + head) if o != 0xffff]
	else:
		places = [o for o in struct.unpack_from(f"<{number}I", b, offs + head) if o != 0xffffffff]
	for o in places:
		e = offs + start + o
		n_bytes, flags = struct.unpack_from("<HH", b, e)
		if flags & 8:                             # short entry: the type is in the flags
			if flags >> 8 == 3:
				uses.add(u32.unpack_from(b, e + 4)[0])
		elif flags & 1:                           # several values
			n, = u32.unpack_from(b, e + 12)
			for i in range(n):
				w = e + n_bytes + 12 * i + 4
				if b[w + 3] == 3:
					uses.add(u32.unpack_from(b, w + 4)[0])
		elif b[e + n_bytes + 3] == 3:
			uses.add(u32.unpack_from(b, e + n_bytes + 4)[0])


def shorten_texts(b, offs, length, uses):
	"""The pool of texts: whoever is not needed any more becomes empty. It keeps its number."""
	head, = u16.unpack_from(b, offs + 2)
	number, styles, flags, texts_start, styles_start = struct.unpack_from("<5I", b, offs + 8)
	utf8 = flags & 0x100
	places = struct.unpack_from(f"<{number}I", b, offs + head)
	if styles:                                       # styles (bold, italic ...) name themselves as a text
		style = styles_start
		while style + 4 <= length:
			name, = u32.unpack_from(b, offs + style)
			if name == 0xffffffff:
				style += 4
				continue
			uses.add(name)
			style += 12
	stop = styles_start if styles else length

	def chunk(i):
		p = q = offs + texts_start + places[i]
		if utf8:
			q += 2 if b[q] & 0x80 else 1
			n = b[q]
			q += 1
			if n & 0x80:
				n = (n & 0x7f) << 8 | b[q]
				q += 1
			q += n + 1
		else:
			n, = u16.unpack_from(b, q)
			q += 2
			if n & 0x8000:
				n = (n & 0x7fff) << 16 | u16.unpack_from(b, q)[0]
				q += 2
			q += 2 * n + 2
		if q > offs + stop:
			raise SystemExit("a text reaches beyond the pool")
		return b[p:q]

	fresh, location, same = bytearray(b"\0\0\0" if utf8 else b"\0\0\0\0"), [], {}
	for i in range(number):
		if i not in uses:
			location.append(0)
			continue
		s = chunk(i)
		if s not in same:
			same[s] = len(fresh)
			fresh += s
		location.append(same[s])
	fresh += bytes(-len(fresh) % 4)
	style_data = b[offs + styles_start:offs + length] if styles else b""
	out = bytearray(b[offs:offs + texts_start]) + fresh
	struct.pack_into(f"<{number}I", out, head, *location)
	struct.pack_into("<I", out, 16, flags & ~1)      # not in alphabetical order any more
	struct.pack_into("<I", out, 24, len(out) if styles else 0)
	out += style_data
	struct.pack_into("<I", out, 4, len(out))
	return out


def shorten(b):
	which, head, length = struct.unpack_from("<HHI", b, 0)
	if which != 2 or length != len(b):
		raise SystemExit("no table")
	uses, packages, pool, gone = set(), [], (0, 0), 0
	for offs, which, k, l in parts(b, head, length):
		if which == 1:
			pool = (offs, l)
			continue
		if which != 0x200:
			raise SystemExit(f"unknown part {which:#x}")
		package, spec = bytearray(b[offs:offs + k]), 0
		for start2, kind2, _, l2 in parts(b, offs + k, offs + l):
			if kind2 == 0x201:
				if not keeps(b, start2 + 20):
					gone += 1
					n, = u16.unpack_from(package, spec + 10)     # so many sections has this type
					if n:
						u16.pack_into(package, spec + 10, n - 1)
					continue
				remember_texts(b, start2, uses)
			elif kind2 == 0x202:
				spec = len(package)
			package += b[start2:start2 + l2]
		u32.pack_into(package, 4, len(package))
		packages.append(package)
	out = bytearray(b[:head]) + shorten_texts(b, *pool, uses)
	for p in packages:
		out += p
	u32.pack_into(out, 4, len(out))
	return bytes(out), gone


def new_apk(raw, files, table):
	"""The same APK with another table: each file stays packed as it is, and is aligned as before"""
	out, directory = bytearray(), bytearray()
	for e in files:
		n1, n2 = struct.unpack_from("<HH", raw, e.header_offset + 26)
		data = raw[e.header_offset + 30 + n1 + n2:][:e.compress_size]
		crc, n_bytes = e.CRC, e.file_size
		if e.filename == "resources.arsc":
			data, crc, n_bytes = table, zlib.crc32(table), len(table)
		name = e.filename.encode()
		limit = 1 if e.compress_type else 16384 if e.filename.endswith(".so") else 4
		padding = -(len(out) + 30 + len(name)) % limit
		head = (20, e.flag_bits & ~8, e.compress_type, 0, 33, crc, len(data), n_bytes, len(name))
		place = len(out)
		out += struct.pack("<IHHHHHIIIHH", 0x04034b50, *head, padding) + name + bytes(padding) + data
		directory += struct.pack("<IHHHHHHIIIHHHHHII", 0x02014b50, 20, *head, 0, 0, 0, 0, e.external_attr, place) + name
	e = raw.rfind(b"PK\5\6")
	catalog, = u32.unpack_from(raw, e + 16)
	if raw[catalog - 16:catalog] == IDENT:              # The PackageManager reads from it whom the app is from. It cannot check it any
		out += raw[catalog - struct.unpack_from("<Q", raw, catalog - 24)[0] - 8:catalog]     # more, and on the system disk it does not.
	place = len(out)
	return bytes(out + directory + struct.pack("<IHHHHIIH", 0x06054b50, 0, 0, len(files), len(files), len(directory), place, 0))


def main(source, dest):
	with open(source, "rb") as f:
		raw = f.read()
	with zipfile.ZipFile(source) as z:
		files = z.infolist()
		before = next((e for e in files if e.filename == "resources.arsc"), None)
		if not before or before.file_size < START or before.compress_type:
			return
		table, gone = shorten(z.read("resources.arsc"))
	if not gone:
		return
	with open(dest, "wb") as f:
		f.write(new_apk(raw, files, table))
	with zipfile.ZipFile(dest) as z:
		def rest(listing):
			return [(e.filename, e.CRC, e.file_size, e.compress_type) for e in listing if e.filename != "resources.arsc"]
		if z.testzip() or rest(z.infolist()) != rest(files):
			raise SystemExit(f"{source}: the new APK is not in order")
	print(f"{before.file_size / 1048576:6.1f} -> {len(table) / 1048576:5.1f} MiB  {source.rsplit('/', 1)[-1]}")


def short(source, dest):
	"""for disk.py: the name of the shortened app, or None if there is nothing to shorten. Finished ones are used again."""
	import os
	if not os.path.exists(dest) and not os.path.exists(dest + ".nothing"):
		main(source, dest + ".new")
		if os.path.exists(dest + ".new"):
			os.replace(dest + ".new", dest)
		else:
			open(dest + ".nothing", "w").close()
	return dest if os.path.exists(dest) else None


if __name__ == "__main__":
	main(*sys.argv[1:3])
