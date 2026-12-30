#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: GPL-2.0-or-later
# Compiles guest/systemui/SyncTile.java into classes4.dex and installs it into
# SystemUI.apk (replacing the unused SyncTile inside SystemUI's own process,
# zero extra Java processes). Preserves the original APK v3 signing block so
# PackageManager reads SystemUI's exact platform certificate on read-only /system_ext.
# Project maintainer: EreCore (Dean Schroeder)
#   systemui_tile.py <SystemUI.apk> <target.apk>
import hashlib
import os
import pathlib
import struct
import subprocess
import sys
import tempfile
import zipfile
import zlib

HERE = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(HERE / "tools/disk"))
from dexpatch import Dex, words  # noqa: E402

JDK = HERE / "build-art/tree/prebuilts/jdk/jdk21/linux-x86/bin"
SDK = HERE / "build-art/tree/prebuilts/sdk/36/public/android.jar"
D8 = pathlib.Path(os.environ.get("NX2P_EXTERNAL", str(pathlib.Path(__file__).resolve().parents[2] / "external"))) / "tools/build-tools/lib/d8.jar"
ZIPALIGN = pathlib.Path(os.environ.get("NX2P_EXTERNAL", str(pathlib.Path(__file__).resolve().parents[2] / "external"))) / "tools/build-tools/zipalign"
SIG_MAGIC = b"APK Sig Block 42"

OLD_NAMES = (
	(b"Lcom/android/systemui/qs/tiles/SyncTile$1$1;", b"Lcom/android/systemui/qs/tiles/SyncTilf$1$1;"),
	(b"Lcom/android/systemui/qs/tiles/SyncTile$1;",   b"Lcom/android/systemui/qs/tiles/SyncTilf$1;"),
	(b"Lcom/android/systemui/qs/tiles/SyncTile;",     b"Lcom/android/systemui/qs/tiles/SyncTilf;"),
)


def uleb(b, i):
	r = s = 0
	while True:
		c = b[i]
		i += 1
		r |= (c & 127) << s
		s += 7
		if c < 128:
			return r, i


def rename_old_synctile(dex_bytes: bytes) -> bytes:
	"""Rename SyncTile* descriptors in classes2.dex by 1 byte ('e'->'f'), keeping
	identical string lengths, strict UTF-16 sort order, and DEX layout."""
	dex = bytearray(dex_bytes)
	ns, os_ = struct.unpack_from("<2I", dex, 56)

	def get_str_span(idx):
		o = struct.unpack_from("<I", dex, os_ + 4 * idx)[0]
		_, start = uleb(dex, o)
		end = dex.index(0, start)
		return start, end

	touched = []
	for i in range(ns):
		st, en = get_str_span(i)
		cur = bytes(dex[st:en])
		for old, new in OLD_NAMES:
			if cur == old:
				assert len(old) == len(new)
				dex[st:en] = new
				touched.append(i)
	if len(touched) != len(OLD_NAMES):
		raise SystemExit(f"Expected {len(OLD_NAMES)} SyncTile strings in classes2.dex, found {len(touched)}")
	# Verify strict UTF-16 sort order around every modified string after all renames
	for i in touched:
		st, en = get_str_span(i)
		cur = bytes(dex[st:en])
		if i > 0:
			ps, pe = get_str_span(i - 1)
			if bytes(dex[ps:pe]) >= cur:
				raise SystemExit(f"DEX sort order broken before {cur!r}")
		if i + 1 < ns:
			ns_, ne_ = get_str_span(i + 1)
			if cur >= bytes(dex[ns_:ne_]):
				raise SystemExit(f"DEX sort order broken after {cur!r}")
	dex[12:32] = hashlib.sha1(dex[32:]).digest()
	struct.pack_into("<I", dex, 8, zlib.adler32(dex[12:]))
	return bytes(dex)


def own_bar(dex_bytes: bytes) -> bytes:
	"""Whether there is a start page that draws the bar with the three buttons: always, says Android 17. Here never, for
	the start page goes when an app needs its memory, and the bar went with it."""
	dex = bytearray(dex_bytes)
	o, = Dex(dex).code(b"Lcom/android/systemui/navigationbar/NavigationBarControllerImpl;", b"supportsTaskbar")
	if words(dex, o) != (0x1012, 0x000f):
		raise SystemExit("NavigationBarControllerImpl.supportsTaskbar is not the one we know")
	struct.pack_into("<H", dex, o + 16, 0x0012)      # const/4 v0, 0
	return bytes(dex)


def overview_or_home(dex_bytes: bytes) -> bytes:
	"""The square button asks the start page for the overview, and did nothing while that is not there
	(stage/front.c). Then it opens the start page, with an extra by which our service in Android knows that the
	overview is wanted (guest/device/ConsoleService.java). The code for that goes where the lock screen was
	asked, which this phone does not have."""
	dex = bytearray(dex_bytes)
	d = Dex(dex)
	o, = d.code(b"Lcom/android/systemui/recents/Recents;", b"toggleRecentApps")
	w = words(dex, o)
	if len(w) != 0x3d or w[0x0f:0x11] != (0x0038, 0x2d) or w[0x21:0x23] != (0x0138, 0x18) or w[0x23] != 0x8254 or \
	   w[0x38] != 0x0e or w[0x39] != 0x106e or w[0x3c] != 0x0e:
		raise SystemExit("Recents.toggleRecentApps is not the one we know")
	starter = b"Lcom/android/systemui/plugins/ActivityStarter;.startActivity:(Landroid/content/Intent;Z)V"
	intent = b"Landroid/content/Intent;"
	wanted = {starter, intent + b".<init>:(Ljava/lang/String;)V", intent + b".addCategory:(Ljava/lang/String;)" + intent,
	          intent + b".putExtra:(Ljava/lang/String;Z)" + intent}
	names = {s.split(b":")[0] for s in wanted}
	m = {s: i for i in range(d.nm) if d.method(i) in names and (s := d.signature(i)) in wanted}
	intents = [i for i in range(d.nt) if d.type_of(i) == intent]
	if set(m) != wanted or len(intents) != 1:
		raise SystemExit("SystemUI does not know what the square button needs")

	def string(reg, s):
		i = d.find_word(s)
		if i is None:
			raise SystemExit(f"{s.decode()} is no string of classes2.dex")
		return [reg << 8 | 0x1a, i] if i < 65536 else [reg << 8 | 0x1b, i & 0xffff, i >> 16]
	fresh = [0x8054, w[0x24], 0x0122, intents[0], *string(2, b"android.intent.action.MAIN"),       # v0 = mActivityStarter; v1 = new Intent(v2)
	       0x2070, m[intent + b".<init>:(Ljava/lang/String;)V"], 0x0021, *string(2, b"android.intent.category.HOME"),
	       0x206e, m[intent + b".addCategory:(Ljava/lang/String;)" + intent], 0x0021,
	       0x1312, 0x306e, m[intent + b".putExtra:(Ljava/lang/String;Z)" + intent], 0x0321, 0x1212,    # v1.putExtra(v2, v3 = true)
	       0x3072, m[starter], 0x0210, 0x000e]                                               # v0.startActivity(v1, true); return
	if len(fresh) > 0x39 - 0x1d:
		raise SystemExit("no room for the square button")
	fresh = [0x1e28, 0] + fresh + [0] * (0x39 - 0x1d - len(fresh))                                   # with an overview: on at 39
	struct.pack_into("<H", dex, o + 16 + 2 * 0x10, 0x1d - 0x0f)
	struct.pack_into(f"<{len(fresh)}H", dex, o + 16 + 2 * 0x1b, *fresh)
	dex[12:32] = hashlib.sha1(dex[32:]).digest()
	struct.pack_into("<I", dex, 8, zlib.adler32(dex[12:]))
	return bytes(dex)


def extract_sig_block(apk_bytes: bytes) -> bytes:
	eocd = apk_bytes.rindex(b"PK\5\6")
	cd_off = struct.unpack_from("<I", apk_bytes, eocd + 16)[0]
	if cd_off < 32 or apk_bytes[cd_off - 16:cd_off] != SIG_MAGIC:
		return b""
	sz = struct.unpack_from("<Q", apk_bytes, cd_off - 24)[0]
	start = cd_off - sz - 8
	if start < 0 or struct.unpack_from("<Q", apk_bytes, start)[0] != sz:
		return b""
	return apk_bytes[start:cd_off]


def inject_sig_block(apk_bytes: bytes, sig_block: bytes) -> bytes:
	if not sig_block:
		return apk_bytes
	eocd = apk_bytes.rindex(b"PK\5\6")
	cd_off = struct.unpack_from("<I", apk_bytes, eocd + 16)[0]
	out = bytearray(apk_bytes[:cd_off] + sig_block + apk_bytes[cd_off:])
	new_eocd = eocd + len(sig_block)
	struct.pack_into("<I", out, new_eocd + 16, cd_off + len(sig_block))
	return bytes(out)


def compile_tile_dex(tmp: pathlib.Path) -> bytes:
	kdir = tmp / "k"
	ddir = tmp / "dex"
	kdir.mkdir()
	ddir.mkdir()
	srcs = sorted((HERE / "guest/systemui/api").glob("*.java")) + [HERE / "guest/systemui/SyncTile.java"]
	subprocess.run(
		[str(JDK / "javac"), "-source", "17", "-target", "17", "-proc:none", "-nowarn",
		 "-cp", str(SDK), "-d", str(kdir)] + [str(s) for s in srcs],
		check=True,
	)
	classes = sorted((kdir / "com/android/systemui/qs/tiles").glob("SyncTile*.class"))
	if not classes:
		raise SystemExit("SyncTile.class was not produced")
	subprocess.run(
		[str(JDK / "java"), "-cp", str(D8), "com.android.tools.r8.D8",
		 "--release", "--min-api", "35", "--lib", str(SDK), "--classpath", str(kdir),
		 "--output", str(ddir)] + [str(c) for c in classes],
		check=True,
	)
	return (ddir / "classes.dex").read_bytes()


def main():
	if len(sys.argv) != 3:
		raise SystemExit(f"usage: {sys.argv[0]} <SystemUI.apk> <target.apk>")
	src, dst = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2])
	sig_block = extract_sig_block(src.read_bytes())
	with tempfile.TemporaryDirectory() as td:
		tmp = pathlib.Path(td)
		new_dex = compile_tile_dex(tmp)
		raw_apk = tmp / "raw.apk"
		aligned_apk = tmp / "aligned.apk"
		with zipfile.ZipFile(src, "r") as zin, zipfile.ZipFile(raw_apk, "w") as zout:
			dex_names = [i.filename for i in zin.infolist() if i.filename.startswith("classes") and i.filename.endswith(".dex")]
			if "classes4.dex" in dex_names:
				raise SystemExit("SystemUI.apk already has classes4.dex")
			for info in zin.infolist():
				data = zin.read(info.filename)
				if info.filename == "classes2.dex":
					data = overview_or_home(own_bar(rename_old_synctile(data)))
				zi = zipfile.ZipInfo(info.filename, date_time=info.date_time)
				zi.compress_type = info.compress_type
				zi.external_attr = info.external_attr
				zi.create_system = info.create_system
				zout.writestr(zi, data, compress_type=info.compress_type)
			zi4 = zipfile.ZipInfo("classes4.dex", date_time=(2009, 1, 1, 0, 0, 0))
			zi4.compress_type = zipfile.ZIP_STORED
			zout.writestr(zi4, new_dex, compress_type=zipfile.ZIP_STORED)
		subprocess.run([str(ZIPALIGN), "-f", "-p", "4", str(raw_apk), str(aligned_apk)], check=True)
		final_bytes = inject_sig_block(aligned_apk.read_bytes(), sig_block)
		dst.parent.mkdir(parents=True, exist_ok=True)
		dst.write_bytes(final_bytes)
	with zipfile.ZipFile(dst, "r") as zchk:
		if zchk.testzip():
			raise SystemExit("patched SystemUI.apk failed zip check")
		assert "classes4.dex" in zchk.namelist()
	print(f"SystemUI tile: classes4.dex ({len(new_dex)} bytes, sig={len(sig_block)} bytes) put in -> {dst}")


if __name__ == "__main__":
	main()
