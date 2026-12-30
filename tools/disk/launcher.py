#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: GPL-2.0-or-later
# What is on the home screen when the phone starts for the first time.
# Project maintainer: EreCore (Dean Schroeder)
#   launcher.py <aapt2> <Launcher-APK> <target>
#
# The package puts phone, messages, browser and camera there. They do not exist on the console, and the dock stayed
# empty. A manufacturer replaces the layout for that (res/xml/default_workspace_*.xml), and that is done here: aapt2
# compiles ours, and it takes the place of the old one. Everything else in the APK stays where it is.
import pathlib
import struct
import subprocess
import sys
import tempfile
import zipfile
import zlib

# each app that there is, exactly once: five at the bottom in the dock, the others above it
BAR = [("com.android.documentsui", "com.android.documentsui.LauncherActivity"), ("org.lineageos.glimpse", "org.lineageos.glimpse.MainActivity"),
          ("org.lineageos.twelve", "org.lineageos.twelve.MainActivity"), ("com.android.calculator2", "com.android.calculator2.Calculator"),
          ("com.android.settings", "com.android.settings.Settings")]
PAGE = [("com.android.deskclock", "com.android.deskclock.DeskClock"), ("org.lineageos.etar", "com.android.calendar.AllInOneActivity")]
CLOCK = ("com.android.deskclock", "com.android.alarmclock.DigitalAppWidgetProvider")
GRID = ["5x5", "5x6", "5x7", "6x5", "6x6", "7x3", "8x3"]   # columns x rows


def usage(aapt2):
	"""the compiled layout. The launcher does not need namespaces and numbers of attributes (AutoInstallsLayout)."""
	z = ['<favorites>', '<appwidget packageName="%s" className="%s" screen="0" x="0" y="0" spanX="5" spanY="2"/>' % CLOCK]
	z += ['<favorite container="-101" screen="%d" x="%d" y="0" packageName="%s" className="%s"/>' % (i, i, p, k) for i, (p, k) in enumerate(BAR)]
	z += ['<favorite screen="0" x="%d" y="-1" packageName="%s" className="%s"/>' % (i, p, k) for i, (p, k) in enumerate(PAGE)]   # lowest row
	with tempfile.TemporaryDirectory() as d:
		d = pathlib.Path(d)
		(d / "res/xml").mkdir(parents=True)
		(d / "res/xml/w.xml").write_text("\n".join(z + ["</favorites>"]))
		(d / "AndroidManifest.xml").write_text('<manifest package="nx2.start"/>')
		subprocess.run([aapt2, "compile", "-o", str(d), str(d / "res/xml/w.xml")], check=True)
		subprocess.run([aapt2, "link", "-o", str(d / "w.apk"), "--manifest", str(d / "AndroidManifest.xml"), str(d / "xml_w.xml.flat")],
		               check=True, stdout=subprocess.DEVNULL)
		with zipfile.ZipFile(d / "w.apk") as a:
			return a.read("res/xml/w.xml")


def main():
	aapt2, source, dest = sys.argv[1:4]
	fresh = usage(aapt2)
	c = zlib.compressobj(9, zlib.DEFLATED, -15)
	packed, crc = c.compress(fresh) + c.flush(), zlib.crc32(fresh)
	apk = bytearray(open(source, "rb").read())
	with zipfile.ZipFile(source) as z:
		location = {e.header_offset: e for e in z.infolist() if e.filename in ["res/xml/default_workspace_%s.xml" % r for r in GRID]}
		directory = z.start_dir
	if len(location) != len(GRID):
		raise SystemExit("the layouts of the launcher have other names than expected")
	i, spots = directory, 0
	while apk[i:i + 4] == b"PK\1\2":
		nl, xl, kl = struct.unpack_from("<HHH", apk, i + 28)
		h = struct.unpack_from("<I", apk, i + 42)[0]
		if h in location:
			e = location[h]
			if e.compress_type != zipfile.ZIP_DEFLATED or len(packed) > e.compress_size:
				raise SystemExit("%s: no room for our layout, %d instead of %d bytes" % (e.filename, len(packed), e.compress_size))
			# in the directory and before the data: checksum and sizes. Switch 8 would mean that they come only after the data
			for head, flag in ((i + 16, i + 8), (h + 14, h + 6)):
				struct.pack_into("<III", apk, head, crc, len(packed), len(fresh))
				struct.pack_into("<H", apk, flag, e.flag_bits & ~8)
			nl2, xl2 = struct.unpack_from("<HH", apk, h + 26)
			d = h + 30 + nl2 + xl2
			apk[d:d + e.compress_size] = packed.ljust(e.compress_size, b"\0")
			spots += 1
		i += 46 + nl + xl + kl
	if spots != len(GRID):
		raise SystemExit("the directory of the APK is not understood")
	open(dest, "wb").write(apk)
	with zipfile.ZipFile(dest) as p:
		if p.testzip() or any(p.read(e.filename) != fresh for e in location.values()):
			raise SystemExit("the new APK is not in order")
	print("Home screen: %d apps in the dock, %d above it and the clock, %d grids" % (len(BAR), len(PAGE), spots))


main()
