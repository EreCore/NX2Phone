#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: GPL-2.0-or-later
# Lets one method of the package's framework.jar answer with a fixed word, three others do nothing, and one
# leave out a call.
# Project maintainer: EreCore (Dean Schroeder)
#   dexpatch.py <framework.jar> <target>
#   dexpatch.py --system <services.jar> <target>                           what is in SYSTEM below
#   dexpatch.py --nothing <App.apk> <target> <Lpackage/Class;.method> ...   these methods of an app do nothing
#
# Zygote.getWrapProperty() looks up "wrap.<process>": what it returns is put before the command
# that starts the process afresh (WrapperInit). Without it the new process stays a fork of Zygote,
# and here, without an MMU, the two would take turns in one memory. For every process it is our
# nx2wrap (guest/start/nx2wrap.cpp), which on the disk has a name that this file already contains:
# there are no 32-bit programs here, so app_process32 is free. A new word would move all others.
# Zygote loads resources and ICU's tables in advance so that all its forks share them. Here every
# program starts afresh and would do so for itself, 0.7 s of each start on the console, mostly for
# things it never uses. Without that they are loaded when they are needed; GrapheneOS, whose
# programs start afresh too, leaves the same out. The web engine (11 MiB in every program, 0.2 s)
# goes the same way.
# And every program kept 1 GiB of addresses for the web view, to share its data between the forks. The web view draws in
# the program itself: a second one would load the same 160 MiB of Chromium again.
# Nothing else is changed, and nothing at all if a method is not the one we know.
import hashlib
import struct
import sys
import zipfile
import zlib

KLASS, METHOD, WORD = b"Lcom/android/internal/os/Zygote;", b"getWrapProperty", b"/system/bin/app_process32"
NOTHING = ((b"Lcom/android/internal/os/ZygoteInit;", b"beginPreload"), (b"Lcom/android/internal/os/ZygoteInit;", b"endPreload"),
	(b"Landroid/content/res/Resources;", b"preloadResources"), (b"Landroid/webkit/WebViewFactory;", b"prepareWebViewInZygote"))
NULL = ((b"Landroid/webkit/WebViewDelegate;", b"isMultiProcessEnabled"),)
WITHOUT = (b"Lcom/android/internal/os/ZygoteInit;", b"preload"), (b"Landroid/net/http/HttpEngine;", b"preload")   # in this method, this call


def uleb(b, i):
	r = s = 0
	while True:
		c = b[i]
		i += 1
		r |= (c & 127) << s
		s += 7
		if c < 128:
			return r, i


class Dex:
	def __init__(self, b):
		self.b = b
		(self.ns, self.os, self.nt, self.ot, _, _, _, _, self.nm, self.om, self.nc, self.oc) = struct.unpack_from("<12I", b, 56)

	def word(self, i):
		o = struct.unpack_from("<I", self.b, self.os + 4 * i)[0]
		_, o = uleb(self.b, o)
		return bytes(self.b[o:self.b.index(0, o)])

	def find_word(self, s):
		lo, hi = 0, self.ns      # sorted by UTF-16, for plain letters that is the same
		while lo < hi:
			m = (lo + hi) // 2
			if self.word(m) < s:
				lo = m + 1
			else:
				hi = m
		return lo if lo < self.ns and self.word(lo) == s else None

	def type_of(self, i):
		return self.word(struct.unpack_from("<I", self.b, self.ot + 4 * i)[0])

	def code(self, class_name, name):
		"""Offsets of the code of all methods of this name, or None if the class is not in this file."""
		for c in range(self.nc):
			k, _, _, _, _, _, data, _ = struct.unpack_from("<8I", self.b, self.oc + 32 * c)
			if self.type_of(k) != class_name:
				continue
			i, n = data, []
			for _ in range(4):
				v, i = uleb(self.b, i)
				n.append(v)
			for _ in range(n[0] + n[1]):
				_, i = uleb(self.b, i)
				_, i = uleb(self.b, i)
			found = []
			for total_bytes in n[2:]:
				m = 0
				for _ in range(total_bytes):
					d, i = uleb(self.b, i)
					_, i = uleb(self.b, i)
					o, i = uleb(self.b, i)
					m += d
					if o and self.word(struct.unpack_from("<HHI", self.b, self.om + 8 * m)[2]) == name:
						found.append(o)
			if not found:
				raise SystemExit(f"{class_name.decode()} has no {name.decode()}")
			return found
		return None

	def method(self, m):
		k, _, n = struct.unpack_from("<HHI", self.b, self.om + 8 * m)
		return self.type_of(k) + b"." + self.word(n)

	def signature(self, m):
		_, p, _ = struct.unpack_from("<HHI", self.b, self.om + 8 * m)
		_, r, a = struct.unpack_from("<III", self.b, struct.unpack_from("<I", self.b, 76)[0] + 12 * p)
		t = struct.unpack_from(f"<{struct.unpack_from('<I', self.b, a)[0]}H", self.b, a + 4) if a else ()
		return self.method(m) + b":(" + b"".join(self.type_of(x) for x in t) + b")" + self.type_of(r)


def answer_word(d, dex, o):
	regs, ins, _, tries, _, length = struct.unpack_from("<HHHHII", dex, o)
	w = d.find_word(WORD)
	if w is None or w > 0xffff or regs - ins < 1 or tries or length < 3:
		raise SystemExit(f"{METHOD.decode()} does not look as expected: registers {regs}/{ins}, {length} words, {tries} try, word {w}")
	# const-string v0, WORD; return-object v0; the rest is never reached
	dex[o + 16:o + 16 + 2 * length] = struct.pack("<HHH", 0x001a, w, 0x0011) + bytes(2 * length - 6)
	return f"answers \"{WORD.decode()}\""


def do_nothing(d, dex, o):
	length = struct.unpack_from("<I", dex, o + 12)[0]
	if 0x000e not in struct.unpack_from(f"<{length}H", dex, o + 16):
		raise SystemExit("one of the methods that should do nothing returns something")
	dex[o + 16:o + 16 + 2 * length] = struct.pack("<H", 0x000e) + bytes(2 * length - 2)   # return-void
	return "does nothing"


def answer_zero(d, dex, o):
	length = struct.unpack_from("<I", dex, o + 12)[0]
	if 0x000f not in (w & 0xff for w in words(dex, o)) or length < 2:
		raise SystemExit("one of the methods that should answer 0 does not return a number")
	dex[o + 16:o + 16 + 2 * length] = struct.pack("<HH", 0x0012, 0x000f) + bytes(2 * length - 4)   # const/4 v0, 0; return v0
	return "answers 0"


def drop_call(d, dex, o):
	length = struct.unpack_from("<I", dex, o + 12)[0]
	spots = []
	for i in range(length - 2):
		op, m, arg = struct.unpack_from("<HHH", dex, o + 16 + 2 * i)
		if op != 0x0071 or arg or m >= d.nm:      # invoke-static without arguments
			continue
		k, _, n = struct.unpack_from("<HHI", dex, d.om + 8 * m)
		if (d.type_of(k), d.word(n)) == WITHOUT[1]:
			spots.append(i)
	if len(spots) != 1:
		raise SystemExit(f"{WITHOUT[1][1].decode()} is called {len(spots)} times, expected once")
	dex[o + 16 + 2 * spots[0]:o + 22 + 2 * spots[0]] = bytes(6)      # nop
	return f"does not call {WITHOUT[1][0].decode()}{WITHOUT[1][1].decode()} any more"


def stays_zero(d, dex, o):
	"""a constructor that keeps its one argument, iput-boolean, no longer keeps it: the field stays false"""
	w = words(dex, o)
	if len(w) != 6 or w[0] & 0xff != 0x70 or w[3] & 0xff != 0x5c or w[5] != 0x0e:
		raise SystemExit("the constructor does not look as expected")
	struct.pack_into("<HH", dex, o + 22, 0, 0)      # nop
	return "always remembers no"


def words(dex, o):
	return struct.unpack_from(f"<{struct.unpack_from('<I', dex, o + 12)[0]}H", dex, o + 16)


def val(old, fresh, long_=False):
	"""const/16 (const-wide/16) with this number, which occurs once, gets another one"""
	def act(d, dex, o):
		w = words(dex, o)
		spots = [i for i in range(len(w) - 1) if w[i] & 0xff == (0x16 if long_ else 0x13) and w[i + 1] == old]
		if len(spots) != 1:
			raise SystemExit(f"the number {old} is there {len(spots)} times, expected once")
		struct.pack_into("<H", dex, o + 18 + 2 * spots[0], fresh)
		return f"takes {fresh} instead of {old}"
	return act


def limit(old, fresh):
	"""const-wide/32 with this number, which occurs once in one of the methods with this name, gets another one"""
	def act(d, dex, o):
		w = words(dex, o)
		spots = [i for i in range(len(w) - 2) if w[i] & 0xff == 0x17 and w[i + 1] | w[i + 2] << 16 == old]
		if len(spots) != 1:
			return None
		struct.pack_into("<HH", dex, o + 18 + 2 * spots[0], fresh & 0xffff, fresh >> 16)
		return f"takes {fresh} instead of {old}"
	return act


def number_for_object(old, fresh):
	""""is there an <old>?" becomes "is <new> not 0?": invoke-virtual {v}, old; move-result-object x; if-nez x. old gives an object, new a number"""
	def act(d, dex, o):
		w = words(dex, o)
		spots = [i for i in range(len(w) - 4) if w[i] == 0x106e and w[i + 1] < d.nm and d.method(w[i + 1]) == old and not w[i + 2] >> 4 and
		           w[i + 3] & 0xff == 0x0c and w[i + 4] & 0xff == 0x39 and w[i + 4] >> 8 == w[i + 3] >> 8]
		others = [m for m in range(d.nm) if d.method(m) == fresh]
		if len(spots) != 1 or len(others) != 1:
			return None
		struct.pack_into("<H", dex, o + 18 + 2 * spots[0], others[0])
		struct.pack_into("<H", dex, o + 22 + 2 * spots[0], w[spots[0] + 3] & 0xff00 | 0x0a)      # move-result
		return f"asks for {fresh.decode().split('.')[-1]} instead of {old.decode().split('.')[-1]}"
	return act


def array_for_list(listing, field):
	""""is it on <list>?" becomes "is <field> not 0?": iget-object a, this, list; iget-object b, x, ..; invoke-static {a, b}; move-result r; if-eqz r"""
	def act(d, dex, o):
		total_bytes, from_ = struct.unpack_from("<II", dex, 80)
		number = {}
		for i in range(total_bytes):
			k, _, n = struct.unpack_from("<HHI", dex, from_ + 8 * i)
			if (name := d.type_of(k) + b"." + d.word(n)) in (listing, field):
				number[name] = i
		w = words(dex, o)
		spots = [i for i in range(len(w) - 8) if w[i] & 0xff == 0x54 and w[i + 1] == number.get(listing) and w[i + 2] & 0xff == 0x54 and
		           w[i + 4] & 0xff == 0x71 and w[i + 7] & 0xff == 0x0a and w[i + 8] == (w[i + 7] & 0xff00 | 0x38) and w[i + 7] >> 8 < 16]
		if len(spots) != 1 or field not in number:
			return None
		i = spots[0]
		struct.pack_into("<8H", dex, o + 16 + 2 * i, 0x52 | (w[i + 2] >> 12 << 4 | w[i + 7] >> 8) << 8, number[field], *[0] * 6)   # iget r, x, field; nop
		return f"asks for {field.decode().split('.')[-1]} instead of {listing.decode().split('.')[-1]}"
	return act


# In the system server.
# While it starts, the policy of the windows waits five seconds for a lock screen to be drawn, twice. There is none here,
# and nobody sees what is drawn until the start page is there (stage/animation.c).
# The program with the bars is persistent: whoever starts those looks whether it has already reported (getThread). It has
# not, seconds after somebody else had to start it, for here a program starts afresh. So it was started a second time and
# the first one, half ready, thrown away. Whether it has a process number is what counts.
# And once a second, for good, it looked for a service that counts how the storage chip of a phone wears out.
# For the web view it starts two programs of its own as soon as the phone is up, each with a Java runtime and the 160 MiB
# of Chromium: one that forks the renderers (here a program starts afresh, and the renderer is a part of the app,
# nx2phone-phone.rc), and one that writes down the relocated data so that all apps can share it (nothing is shared here).
# The keyboard is only started for a view that calls itself a text editor (phone_disk.sh), or it would hold 280 MiB all
# the time. A browser does not say so of a field on a page, and none came up there (run 0054). What the field takes counts.
# A program that is started through a wrapper, here every one, has 20 minutes until it reports. One that ended before that
# was waited for so long, and everything that needed it stood still (run 0063). The memory guard tells it at once
# (stage/memory.c); this is for whatever it does not see.
P = b"Lcom/android/server/am/ProcessRecord;."
# And it takes almost four seconds until it is there for the first time. Whoever asked again after three had it start from the
# beginning.
I = b"Lcom/android/server/inputmethod/InputMethodManagerService;"
B = b"Lcom/android/server/inputmethod/InputMethodBindingController;"
SYSTEM = {(b"Lcom/android/server/policy/PhoneWindowManager;", b"<init>"): val(5000, 1),
          (I, b"shouldPreventImeStartupLocked"): array_for_list(I + b".mPreventImeStartupBypassedApps", b"Landroid/view/inputmethod/EditorInfo;.inputType"),
          (B, b"setImeVisibleOrReconnect"): val(3000, 15000, long_=True),
          (B, b"tryReuseConnection"): val(3000, 15000, long_=True),
          (b"Lcom/android/server/am/ActivityManagerService;", b"addAppLocked"): number_for_object(P + b"getThread", P + b"getPid"),
          (b"Lcom/android/server/am/ProcessList;", b"handleProcessStartedLocked"): limit(1200000, 90000),
          (b"Lcom/android/server/StorageManagerService;", b"connectStoraged"): do_nothing,
          (b"Lcom/android/server/webkit/SystemImpl;", b"ensureZygoteStarted"): do_nothing,
          (b"Lcom/android/server/webkit/SystemImpl;", b"onWebViewProviderChanged"): answer_zero}


def main():
	if sys.argv[1] == "--system":
		source, dest = sys.argv[2:4]
		pending = dict(SYSTEM)
	elif sys.argv[1] == "--home":
		# The start page of Android 17 draws the bar with the three buttons itself, whatever is set, and so the bar
		# went with it when an app needed the memory (stage/front.c). The system UI has a bar of its own, and stays.
		source, dest = sys.argv[2:4]
		# Without the second one it tries all the same, as for a small screen, and ends for want of a layout.
		pending = {(b"Lcom/android/launcher3/deviceprofile/TaskbarConfiguration;", b"<init>"): stays_zero,
		         (b"Lcom/android/launcher3/taskbar/PerDisplayTaskbarResource;", b"isTaskbarEnabled"): answer_zero}
	elif sys.argv[1] == "--nothing":
		source, dest = sys.argv[2:4]
		pending = {tuple(x.encode() for x in m.rsplit(".", 1)): do_nothing for m in sys.argv[4:]}
	else:
		source, dest = sys.argv[1:3]
		pending = {(KLASS, METHOD): answer_word, **{n: do_nothing for n in NOTHING}, **{n: answer_zero for n in NULL}, WITHOUT[0]: drop_call}
	jar = bytearray(open(source, "rb").read())
	with zipfile.ZipFile(source) as z:
		for e in z.infolist():
			if not e.filename.endswith(".dex"):
				continue
			nl, xl = struct.unpack_from("<HH", jar, e.header_offset + 26)
			from_ = e.header_offset + 30 + nl + xl
			if e.compress_type != zipfile.ZIP_STORED:
				raise SystemExit(f"{e.filename} is packed, expected unpacked")
			dex = bytearray(jar[from_:from_ + e.file_size])
			d, fresh = Dex(dex), False
			for (class_name, name), act in list(pending.items()):
				places = d.code(class_name, name)
				if places is None:
					continue
				done = [t for o in places if (t := act(d, dex, o))]      # of several with this name only one may be meant
				if len(done) != 1:
					raise SystemExit(f"{class_name.decode()}{name.decode()}: {len(done)} of {len(places)} look as expected")
				print(f"{e.filename}: {name.decode()} {done[0]}")
				del pending[(class_name, name)]
				fresh = True
			if not fresh:
				continue
			dex[12:32] = hashlib.sha1(dex[32:]).digest()
			struct.pack_into("<I", dex, 8, zlib.adler32(dex[12:]))
			jar[from_:from_ + e.file_size] = dex
			crc = zlib.crc32(dex)
			if struct.unpack_from("<I", jar, e.header_offset + 14)[0]:
				struct.pack_into("<I", jar, e.header_offset + 14, crc)
			# the same sum once more in the directory at the end of the file
			i = jar.rindex(b"PK\5\6")
			i, spots = struct.unpack_from("<I", jar, i + 16)[0], 0
			while jar[i:i + 4] == b"PK\1\2":
				nl, xl, kl = struct.unpack_from("<HHH", jar, i + 28)
				if struct.unpack_from("<I", jar, i + 42)[0] == e.header_offset:
					struct.pack_into("<I", jar, i + 16, crc)
					spots += 1
				i += 46 + nl + xl + kl
			if spots != 1:
				raise SystemExit("the directory of the JAR is not understood")
	if pending:
		raise SystemExit("not found: " + ", ".join(k.decode() + n.decode() for k, n in pending))
	with open(dest, "wb") as h:
		h.write(jar)
	with zipfile.ZipFile(dest) as p:
		if p.testzip():
			raise SystemExit("the new JAR is not in order")


if __name__ == "__main__":
	main()
