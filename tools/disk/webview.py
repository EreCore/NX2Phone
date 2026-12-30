#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The WebView of LineageOS (com.android.webview), stored the way our runtime loads it best.
Project maintainer: EreCore (Dean Schroeder)

  webview.py <webview.apk> <target folder, product/app/webview on the disk>

The APK has the libraries twice, 84 MiB of it for 32 bit. Those for 64 bit go into the folder beside it, where PackageManager looks for them as well for an app of the system: there the
loader can prepare them once (prepare.c); in an APK it would have to search 126 MiB of code at every start.
How Chromium runs here is in /data/local/tmp/webview-command-line (nx2phone-phone.rc). One instruction is
changed, see PATCHES.
"""
import hashlib, os, struct, sys, zipfile

import languages


# Chromium keeps a list of its shared memory, by address (SharedMemoryTracker, for statistics). Whoever
# maps the same one twice gets two addresses on Linux, and here twice the same one: all programs lie in
# one address space. When it is given back the second time, the entry is missing, and the program ends itself (CHECK). Now
# only its lock is given back in this place. It holds for exactly this version; with a new one the place has to be looked for again.
PATCHES = {
	"1e7f52e874ef4cf43c63afca9c0b6a130195b0b9df162333b8177c2c5b3ffeef": (       # 159.0.8154.80, arm64
		(0x1c87434, (0xd503233f, 0xa9bd7bfd, 0xf9000bf5, 0xa9024ff4, 0x910003fd)),      # here the function begins
		(0x1c87508, (0x91002260, 0xa9424ff4, 0xf9400bf5, 0xa8c37bfd, 0xd50323bf)),      # give back the lock and return
		(0x1c8753c, (0xd4200000, 0xd4400000), (0x17fffff3,))),                          # brk -> there
}


def patches(name, d):
	spots = PATCHES.get(hashlib.sha256(d).hexdigest())
	if spots is None:
		raise SystemExit(f"{name}: an unknown version of Chromium, the places in PATCHES have to be looked for again")
	d = bytearray(d)
	for place, old, *fresh in spots:
		if struct.unpack_from(f"<{len(old)}I", d, place) != old:
			raise SystemExit(f"{name}: at {place:#x} there is something else than expected")
		for n in fresh:
			struct.pack_into(f"<{len(n)}I", d, place, *n)
	return bytes(d)


def main(source, dest):
	with open(source, "rb") as f:
		raw = f.read()
	with zipfile.ZipFile(source) as z:
		everything = z.infolist()
		libraries = [e for e in everything if e.filename.startswith("lib/arm64-v8a/") and e.filename.endswith(".so")]
		if not any(e.filename.endswith("/libwebviewchromium.so") for e in libraries):
			raise SystemExit(f"{source}: no WebView for 64 bit")
		os.makedirs(os.path.join(dest, "lib/arm64"), exist_ok=True)
		for e in libraries:
			name, contents = os.path.basename(e.filename), z.read(e)
			with open(os.path.join(dest, "lib/arm64", name), "wb") as f:
				f.write(patches(name, contents) if name == "libwebviewchromium.so" else contents)
		keeps = [e for e in everything if not e.filename.startswith("lib/")]
		table = z.read("resources.arsc")
	fresh = os.path.join(dest, "webview.apk")
	with open(fresh, "wb") as f:
		f.write(languages.new_apk(raw, keeps, table))
	with zipfile.ZipFile(fresh) as z:
		if z.testzip() or [(e.filename, e.CRC) for e in z.infolist()] != [(e.filename, e.CRC) for e in keeps]:
			raise SystemExit(f"{fresh} is not in order")
	print(f"WebView: {len(raw) >> 20} -> {os.path.getsize(fresh) >> 20} MiB, and {sum(e.file_size for e in libraries) >> 20} MiB of libraries")


if __name__ == "__main__":
	main(*sys.argv[1:3])
