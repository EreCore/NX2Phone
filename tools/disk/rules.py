# SPDX-License-Identifier: GPL-2.0-or-later
# Owners, modes, capabilities and SELinux labels for files we add ourselves, by the same rules
# the official build applies to its own.
# Project maintainer: EreCore (Dean Schroeder)
#
#   rules.py <package folder>     self-test: for each file of the package the rules have to give
#                                 exactly what is in its images
#
# FOLDER and FILES are android_dirs and android_files of system/core/libcutils/fs_config.cpp
# (Copyright 2007 The Android Open Source Project, Apache License 2.0), taken over by a script.
import fnmatch
import os
import re
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import unpack  # noqa: E402

# mode, uid, gid, capabilities, pattern; the first match counts
FOLDER = (
	(0o0770, 1000, 2001, 0, "cache"),
	(0o0555, 0, 0, 0, "config"),
	(0o0771, 1000, 1000, 0, "data/app"),
	(0o0771, 1000, 1000, 0, "data/app-private"),
	(0o0771, 1000, 1000, 0, "data/app-ephemeral"),
	(0o0771, 0, 0, 0, "data/dalvik-cache"),
	(0o0771, 1000, 1000, 0, "data/data"),
	(0o0771, 2000, 2000, 0, "data/local/tmp"),
	(0o0771, 2000, 2000, 0, "data/local"),
	(0o0770, 1014, 1014, 0, "data/misc/dhcp"),
	(0o0771, 1037, 1037, 0, "data/misc/shared_relro"),
	(0o1771, 1000, 9998, 0, "data/misc"),
	(0o0775, 1023, 1023, 0, "data/media/Music"),
	(0o0775, 1023, 1023, 0, "data/media"),
	(0o0775, 0, 0, 0, "data/preloads"),
	(0o0771, 1000, 1000, 0, "data"),
	(0o0755, 0, 1000, 0, "mnt"),
	(0o0751, 0, 2000, 0, "product/bin"),
	(0o0777, 0, 0, 0, "sdcard"),
	(0o0751, 0, 1028, 0, "storage"),
	(0o0751, 0, 2000, 0, "system/bin"),
	(0o0755, 0, 0, 0, "system/etc/ppp"),
	(0o0755, 0, 2000, 0, "system/vendor"),
	(0o0750, 0, 2000, 0, "system/xbin"),
	(0o0751, 0, 2000, 0, "system_ext/bin"),
	(0o0751, 0, 2000, 0, "vendor/bin"),
	(0o0755, 0, 2000, 0, "vendor"),
)
FILES = (
	(0o0644, 1000, 1000, 0, "data/app/*"),
	(0o0644, 1000, 1000, 0, "data/app-ephemeral/*"),
	(0o0644, 1000, 1000, 0, "data/app-private/*"),
	(0o0644, 10000, 10000, 0, "data/data/*"),
	(0o0644, 1023, 1023, 0, "data/media/*"),
	(0o0600, 0, 0, 0, "default.prop"),
	(0o0600, 0, 0, 0, "system/etc/prop.default"),
	(0o0600, 0, 0, 0, "odm/build.prop"),
	(0o0600, 0, 0, 0, "odm/default.prop"),
	(0o0600, 0, 0, 0, "odm/etc/build.prop"),
	(0o0444, 0, 0, 0, "odm/etc/fs_config_dirs"),
	(0o0444, 0, 0, 0, "odm/etc/fs_config_files"),
	(0o0444, 0, 0, 0, "oem/etc/fs_config_dirs"),
	(0o0444, 0, 0, 0, "oem/etc/fs_config_files"),
	(0o0600, 0, 0, 0, "product/build.prop"),
	(0o0600, 0, 0, 0, "product/etc/build.prop"),
	(0o0444, 0, 0, 0, "product/etc/fs_config_dirs"),
	(0o0444, 0, 0, 0, "product/etc/fs_config_files"),
	(0o0600, 0, 0, 0, "system_ext/build.prop"),
	(0o0600, 0, 0, 0, "system_ext/etc/build.prop"),
	(0o0444, 0, 0, 0, "system_ext/etc/fs_config_dirs"),
	(0o0444, 0, 0, 0, "system_ext/etc/fs_config_files"),
	(0o0755, 0, 2000, 0, "system/bin/crash_dump32"),
	(0o0755, 0, 2000, 0, "system/bin/crash_dump64"),
	(0o0755, 0, 2000, 0, "system/bin/debuggerd"),
	(0o0550, 1036, 1036, 0, "system/bin/logd"),
	(0o0700, 0, 0, 0, "system/bin/secilc"),
	(0o0750, 0, 0, 0, "system/bin/uncrypt"),
	(0o0600, 0, 0, 0, "system/build.prop"),
	(0o0444, 0, 0, 0, "system/etc/fs_config_dirs"),
	(0o0444, 0, 0, 0, "system/etc/fs_config_files"),
	(0o0440, 0, 2000, 0, "system/etc/init.goldfish.rc"),
	(0o0550, 0, 2000, 0, "system/etc/init.goldfish.sh"),
	(0o0550, 0, 2000, 0, "system/etc/init.ril"),
	(0o0555, 0, 0, 0, "system/etc/ppp/*"),
	(0o0555, 0, 0, 0, "system/etc/rc.*"),
	(0o0750, 0, 0, 0, "vendor/bin/install-recovery.sh"),
	(0o0600, 0, 0, 0, "vendor/build.prop"),
	(0o0600, 0, 0, 0, "vendor/default.prop"),
	(0o0440, 0, 0, 0, "vendor/etc/recovery.img"),
	(0o0444, 0, 0, 0, "vendor/etc/fs_config_dirs"),
	(0o0444, 0, 0, 0, "vendor/etc/fs_config_files"),
	(0o6755, 0, 0, 0, "system/xbin/procmem"),
	(0o4750, 0, 2000, 0, "system/xbin/su"),
	(0o0700, 1000, 2000, 1 << 36, "system/bin/inputflinger"),
	(0o0750, 0, 2000, 0xc0, "system/bin/run-as"),
	(0o0750, 0, 2000, 0xc0, "system/bin/simpleperf_app_runner"),
	(0o0755, 0, 0, 0, "first_stage_ramdisk/system/bin/e2fsck"),
	(0o0755, 0, 0, 0, "first_stage_ramdisk/system/bin/linker64"),
	(0o0755, 0, 0, 0, "first_stage_ramdisk/system/bin/resize2fs"),
	(0o0755, 0, 0, 0, "first_stage_ramdisk/system/bin/snapuserd"),
	(0o0755, 0, 0, 0, "first_stage_ramdisk/system/bin/snapuserd_ramdisk"),
	(0o0755, 0, 0, 0, "first_stage_ramdisk/system/bin/tune2fs"),
	(0o0755, 0, 0, 0, "first_stage_ramdisk/system/bin/fsck.f2fs"),
	(0o0755, 0, 0, 0, "bin/*"),
	(0o0755, 0, 0, 0, "first_stage.sh"),
	(0o0640, 0, 2000, 0, "fstab.*"),
	(0o0750, 0, 2000, 0, "init*"),
	(0o0644, 0, 0, 0, "*.rc"),
	(0o0755, 0, 2000, 0, "odm/bin/*"),
	(0o0644, 0, 0, 0, "odm/framework/*"),
	(0o0644, 0, 0, 0, "odm/app/*"),
	(0o0644, 0, 0, 0, "odm/priv-app/*"),
	(0o0755, 0, 2000, 0, "product/bin/*"),
	(0o0644, 0, 0, 0, "product/framework/*"),
	(0o0644, 0, 0, 0, "product/app/*"),
	(0o0644, 0, 0, 0, "product/priv-app/*"),
	(0o0755, 0, 2000, 0, "system/bin/*"),
	(0o0755, 0, 2000, 0, "system/xbin/*"),
	(0o0644, 0, 0, 0, "system/framework/*"),
	(0o0644, 0, 0, 0, "system/app/*"),
	(0o0644, 0, 0, 0, "system/priv-app/*"),
	(0o0755, 0, 2000, 0, "system_ext/bin/*"),
	(0o0644, 0, 0, 0, "system_ext/framework/*"),
	(0o0644, 0, 0, 0, "system_ext/app/*"),
	(0o0644, 0, 0, 0, "system_ext/priv-app/*"),
	(0o0755, 0, 2000, 0, "vendor/bin/*"),
	(0o0755, 0, 2000, 0, "vendor/xbin/*"),
	(0o0644, 0, 0, 0, "vendor/framework/*"),
	(0o0644, 0, 0, 0, "vendor/app/*"),
	(0o0644, 0, 0, 0, "vendor/priv-app/*"),
)
CONTEXTS = ("/system/etc/selinux/plat_file_contexts", "/system_ext/etc/selinux/system_ext_file_contexts",
            "/product/etc/selinux/product_file_contexts", "/vendor/etc/selinux/vendor_file_contexts",
            "/odm/etc/selinux/odm_file_contexts")
_PARTS = ("odm/", "oem/", "product/", "system_ext/", "vendor/")


class Failure(Exception):
	pass


def _fits(folder, pattern, where):
	if folder:
		where = where.rstrip("/") + "/"
		if not pattern.endswith("/*"):
			pattern = pattern.rstrip("/") + "/*"
	if fnmatch.fnmatchcase(where, pattern):
		return True
	if where.startswith(("system/product/", "system/system_ext/", "system/vendor/", "vendor/odm/")):
		inside = where.partition("/")[2]
		return inside.startswith(_PARTS) and fnmatch.fnmatchcase(inside, pattern)
	return False


def owner(where, folder):
	"""(mode, uid, gid, capability xattr or b"") for a path of the device."""
	p = where.strip("/")
	for mode, uid, gid, caps, pattern in FOLDER if folder else FILES:
		if _fits(folder, pattern, p):
			# version 2: effective bit, then permitted and inheritable, low and high words
			xattr = struct.pack("<5I", 0x02000001, caps & 0xffffffff, 0, caps >> 32, 0) if caps else b""
			return mode, uid, gid, xattr
	return 0o755 if folder else 0o644, 0, 0, b""


class Labels:
	"""Labels from file_contexts, chosen as libselinux does: exact paths first, then the last pattern that matches."""

	def __init__(self, texts):
		"""texts: [(name, contents)] in the order of loading."""
		pattern, exact = [], []
		for name, t in texts:
			for nr, line in enumerate(t.splitlines(), 1):
				w = line.split()
				if not w or w[0].startswith("#"):
					continue
				if len(w) not in (2, 3) or (len(w) == 3 and not re.fullmatch(r"-[-dlcbps]", w[1])):
					raise Failure(f"{name}:{nr}: line is not understood")
				which = "" if len(w) == 2 else "f" if w[1] == "--" else w[1][1]
				fixed = self._fixed(w[0])
				try:
					e = (fixed, re.compile(w[0], re.S), which, w[-1])
				except re.error as x:
					raise Failure(f"{name}:{nr}: {x}") from None
				(pattern if fixed != self._plain(w[0]) else exact).append(e)
		self.rules = list(reversed(pattern + exact))

	@staticmethod
	def _plain(r):
		"""The path itself if the expression has no special characters, else something no prefix equals."""
		return re.sub(r"\\(.)", r"\1", r) if not re.search(r"(?<!\\)[.^$?*+|\[({]", r) else None

	@staticmethod
	def _fixed(r):
		"""Characters every match begins with: a quick test before the expression."""
		out, i = "", 0
		while i < len(r):
			c = r[i]
			if c in ".^$?*+|[({":
				# a quantifier belongs to the character before it, an alternative to everything
				if c == "|":
					return ""
				return out[:-1] if c in "?*{" and out else out
			if c == "\\":
				i += 1
				c = r[i]
			out += c
			i += 1
		return out

	def finder(self, where, which):
		for fixed, expression, a, context in self.rules:
			if (not a or a == which) and where.startswith(fixed) and expression.fullmatch(where):
				return None if context == "<<none>>" else context
		return None


def from_tree(parse):
	"""Labels from the files of a tree. read(path) returns bytes or None."""
	texts = [(p, b.decode("ascii")) for p in CONTEXTS if (b := parse(p)) is not None]
	if not texts:
		raise Failure("plat_file_contexts is missing")
	return Labels(texts)


def main(a):
	if len(a) != 1:
		print("rules.py <package folder>", file=sys.stderr)
		return 2

	def parse(p):
		try:
			with open(a[0] + p, "rb") as f:
				return f.read()
		except FileNotFoundError:
			return None

	et = from_tree(parse)
	n, wrong = 0, []
	for z in unpack.read_table(os.path.join(a[0], "attribute.tsv")):
		# modules bring their own rules, and mke2fs makes lost+found
		if z["image"].startswith("apex:") or z["path"].endswith("/lost+found"):
			continue
		n += 1
		mode, uid, gid, cap = owner(z["path"], z["kind"] == "d")
		if z["kind"] == "l":
			mode = int(z["rights"], 8)  # nobody looks at the mode of a link
		actual = (z["rights"], z["uid"], z["gid"], z["capability"], z["selinux"])
		expected = (f"{mode:04o}", str(uid), str(gid), cap.hex(), et.finder(z["path"], z["kind"]) or "")
		if actual != expected:
			wrong.append(f"{z['image']} {z['path']}: package {actual}, rules {expected}")
	for f in wrong:
		print("FAIL", f)
	print(f"{n} files of the package against the rules, {len(wrong)} differences")
	return bool(wrong)


if __name__ == "__main__":
	sys.exit(main(sys.argv[1:]))
