#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: GPL-2.0-or-later
"""Makes what can go to the public out of a finished package of stage 5, and checks before that whether it may.
Project maintainer: EreCore (Dean Schroeder)

  publish.py check <package folder>                   only the checks
  publish.py package <package folder> <target folder>  checks, ZIP with licenses/contents, SHA256SUMS, SOURCES-SHA256SUMS, SOURCE_ACCESS.md, RELEASE_NOTES.md
  publish.py sources <package folder> <target folder> [--fetch]
                                                      the source archives; without --fetch only what is here already
  publish.py report <package folder> <target folder>  RELEASE_AUDIT_REPORT.md out of the checks and of tests.tsv in the
                                                      target folder (PASS/OPEN, name, evidence), what was checked by hand
Nothing is uploaded here.
"""
import csv
import datetime
import gzip
import hashlib
import io
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import zipfile

Q = pathlib.Path(__file__).resolve().parents[2]
O = pathlib.Path(__file__).resolve().parent / "public"
HOME = pathlib.Path.home()
SOURCES = pathlib.Path(__file__).resolve().parents[2] / "external"
VERSION = (Q / "VERSION").read_text().strip()
# words that must not be in anything that is published
PRIVATE = [os.environ.get("USER", "?") + "@", str(HOME)]
if (_p := HOME / ".config/nx2phone/private.txt").exists():      # what gives somebody away only here, one a line: it is not in this script either
	PRIVATE += _p.read_text().split()
# the words alone are in every program that reads such keys; and Google's sign-in keys
KEY = re.compile(rb"BEGIN (?:[A-Z]+ )?PRIVATE KEY-----\s*[A-Za-z0-9+/]{40}|(?:aas_et/|ya29\.)[A-Za-z0-9_-]{60}")
SHA256_RE = re.compile(r"^[0-9a-f]{64}$")
report = []


def verdict(name, good, evidence):
	report.append((name, good, evidence))
	print(f"{'PASS  ' if good else 'ERROR'}  {name}: {evidence}", flush=True)
	return good


def total(p):
	with open(p, "rb") as f:
		return hashlib.file_digest(f, "sha256").hexdigest()


def the_run(*a, **k):
	if "env" not in k:
		k["env"] = {**os.environ, "LC_ALL": "C"}
	return subprocess.run([str(x) for x in a], capture_output=True, text=True, errors="replace", **k)


class Disk:
	"""an ext4 out of pieces of a gigabyte, only read"""
	def __init__(self, folder, name, temp):
		self.picture = temp / name
		with open(self.picture, "wb") as z:
			for s in sorted(folder.glob(f"{name}.[0-9][0-9][0-9]")):
				with open(s, "rb") as q:
					shutil.copyfileobj(q, z, 1 << 24)

	def command(self, text):
		return the_run("debugfs", "-f", "-", self.picture, input=text).stdout

	def paths(self):
		"""all files and folders"""
		pending, everything = ["/"], set()
		while pending:
			o, pending = pending[:200], pending[200:]
			out = self.command("".join(f'ls -p "{p}"\n' for p in o))
			parts = re.split(r"^debugfs: +ls -p .*$", out, flags=re.M)[1:]
			for p, t in zip(o, parts):
				for z in t.splitlines():
					f = z.split("/")
					if len(f) < 7 or f[5] in (".", "..", ""):
						continue
					q = p.rstrip("/") + "/" + f[5]
					everything.add(q)
					if f[2].startswith("04"):
						pending.append(q)
		return everything

	def parse(self, where, temp):
		z = temp / "piece"
		z.unlink(missing_ok=True)
		self.command(f'dump "{where}" "{z}"\n')
		return z.read_bytes() if z.exists() else b""


def private(file_name):
	"""which private words are in a file, also in a very large one"""
	da, rest = set(), b""
	with open(file_name, "rb") as f:
		while b := f.read(1 << 25):
			b = rest + b
			da |= {w for w in PRIVATE if w.encode() in b}
			if KEY.search(b):
				da.add("a secret key")
			rest = b[-128:]
	return da


def verify(package, temp):
	w = package / "SD/switch/NX2Phone"
	disk, data = Disk(w / "disk", "root", temp), Disk(w / "disk", "data", temp)
	paths = disk.paths()
	verdict("System disk can be read", len(paths) > 4000 and "/system/framework/framework.jar" in paths, f"{len(paths)} files and folders")
	theirs = {z.strip() for z in open(Q / "tools/disk/selection/proprietary.txt", encoding="utf-8") if z.startswith("/")}
	still_there = sorted(theirs & paths)
	verdict("No proprietary files of Google", not still_there, ", ".join(still_there[:5]) or f"none of the {len(theirs)} in proprietary.txt")
	full = [p for p in paths if re.fullmatch(r"/(system|system_ext|product)/apex/.*apex", p) and len(disk.parse(p, temp)) > 3 << 20]
	verdict("Modules are only shells", not full, ", ".join(full[:3]) or "no image in them, and no foreign kernel")
	listings = [p for p in ("/system/etc/NOTICE.xml.gz", "/system_ext/etc/NOTICE.xml.gz", "/product/etc/NOTICE.xml.gz") if p in paths]
	verdict("License lists on the phone", len(listings) == 3, ", ".join(listings))
	own = disk.parse("/product/etc/build.prop", temp).decode("utf-8", "replace")
	verdict("calls itself unofficial", "ro.lineage.releasetype=UNOFFICIAL" in own and "ro.product.product.model=NX2Phone" in own,
	         "model NX2Phone, release type UNOFFICIAL")
	for n, b in (("system disk", disk.picture), ("data", data.picture)):
		r = the_run("e2fsck", "-fn", b)
		verdict(f"File system in order: {n}", r.returncode == 0, r.stdout.strip().splitlines()[-1][-90:] if r.stdout.strip() else r.stderr[-90:])
		p = private(b)
		verdict(f"Nothing private: {n}", not p, ", ".join(sorted(p)) or "no user name, no computer, no address, no key")
	d = data.paths()
	apps = sorted(p.split("/")[4].split("-")[0] for p in d if re.fullmatch(r"/data/app/[^/]+/[^/]+|/app/~~[^/]+/[^/]+", p))
	verdict("Data without apps", not apps, ", ".join(apps) or "no app installed before, F-Droid and Fennec come with the first start")
	nro = w / "NX2Phone.nro"
	t = the_run("strings", "-n", "6", nro).stdout
	verdict("Program: version and name", f"{VERSION}+{package.name.rsplit('-', 1)[1]}" in t and "EreCore (Dean Schroeder)" in t, f"{VERSION}+{package.name.rsplit('-', 1)[1]}")
	verdict("Program without the connection to the PC", "bridge/key" not in t, "that is only in the Dev version")
	p = private(nro)
	verdict("Nothing private: program", not p, ", ".join(sorted(p)) or "checked")
	expected = {z.split()[1]: z.split()[0] for z in open(Q / "tools/release/apps.sha256") if z.strip()}
	actual = {total(x) for x in (w / "apps").glob("*.apk")}
	verdict("Apps unchanged from f-droid.org", actual == set(expected.values()), ", ".join(sorted(x.name for x in (w / "apps").glob("*.apk"))))
	return all(g for _, g, _ in report), paths


def fill_in(name, values):
	t = (O / name).read_text(encoding="utf-8")
	for k, v in values.items():
		t = t.replace(f"@{k}@", str(v))
	if m := re.search(r"@[A-Z_]{3,}@", t):
		raise SystemExit(f"{name}: {m[0]} is not filled in")
	return t


def module_lists(dest):
	"""the license lists of the official build: three for the system and one for each module"""
	dest.mkdir(parents=True)
	for t in ("system", "system_ext", "product"):
		(dest / f"{t}.xml").write_bytes(gzip.decompress((SOURCES / f"package/{t}/etc/NOTICE.xml.gz").read_bytes()))
	n = 0
	for p in sorted((SOURCES / "package/system/apex").glob("*.*apex")):
		z = zipfile.ZipFile(p)
		if "original_apex" in z.namelist():
			z = zipfile.ZipFile(io.BytesIO(z.read("original_apex")))
		for x in z.namelist():
			if x.endswith("NOTICE.html.gz"):
				(dest / f"{p.name.rsplit('.', 1)[0]}.html").write_bytes(gzip.decompress(z.read(x)))
				n += 1
	return n


def directory(package, paths, w):
	"""what is in the package, for people"""
	module = [z.split("\t")[:2] for z in open(SOURCES / "package/apex.tsv").read().splitlines()[1:]]
	apps = sorted({p for p in paths if p.endswith(".apk")})
	t = [f"NX2Phone {VERSION}, revision {package.name.rsplit('-', 1)[1]}", "Project maintainer: EreCore (Dean Schroeder)", "",
	     "== Files on the memory card ==", *(f"{total(x)}  {x.stat().st_size:>11}  {x.relative_to(w.parent)}" for x in sorted(w.rglob("*")) if x.is_file()
	                                        and "licenses" not in x.parts), "",
	     f"== Android modules ({len(module)}) ==", *(f"{a}  {b}" for a, b in module), "",
	     f"== Android apps on the system disk ({len(apps)}) ==", *apps, "",
	     f"== All {len(paths)} files and folders on the system disk ==", *sorted(paths)]
	return "\n".join(t) + "\n"


def build_package(package, dest):
	with tempfile.TemporaryDirectory(dir=dest.parent) as t:
		good, paths = verify(package, pathlib.Path(t))
	if not good:
		raise SystemExit("It must not go out like this.")
	p = dest / "package"
	shutil.rmtree(p, ignore_errors=True)
	w = p / "switch/NX2Phone"
	w.parent.mkdir(parents=True)
	subprocess.run(["cp", "-r", "--reflink=auto", package / "SD/switch/NX2Phone", w], check=True)
	(w / "manifest.sha256").unlink()
	values = {"VERSION": VERSION}
	shutil.copy(Q / "LICENSE", w / "LICENSE")
	(w / "THIRD_PARTY_NOTICES.md").write_text(fill_in("THIRD_PARTY_NOTICES.md", values), encoding="utf-8")
	(w / "CHANGES.md").write_text(fill_in("CHANGES.md", values), encoding="utf-8")
	shutil.copytree(O / "licenses", w / "licenses")
	print(module_lists(w / "licenses/android"), "license lists of modules")
	(p / "README.md").write_text(fill_in("README.md", values), encoding="utf-8")
	(p / "SOURCE_ACCESS.md").write_text(source_page(package, dest), encoding="utf-8")
	(p / "PACKAGE_MANIFEST.txt").write_text(directory(package, paths, w), encoding="utf-8")
	everything = sorted(x for x in p.rglob("*") if x.is_file())
	(p / "SHA256SUMS").write_text("".join(f"{total(x)}  {x.relative_to(p)}\n" for x in everything))
	z = dest / f"NX2Phone-{VERSION}.zip"
	z.unlink(missing_ok=True)
	subprocess.run(["7z", "a", "-tzip", "-mx=6", "-mmt=on", "-bso0", "-bsp0", z, "switch", "README.md", "SOURCE_ACCESS.md", "PACKAGE_MANIFEST.txt",
	                "SHA256SUMS"], cwd=p, check=True)
	with zipfile.ZipFile(z) as q:      # read each file once more from the finished ZIP file
		expected = dict(reversed(l.split("  ", 1)) for l in q.read("SHA256SUMS").decode().splitlines())
		wrong = 0
		for n, s in expected.items():
			with q.open(n) as f:
				wrong += hashlib.file_digest(f, "sha256").hexdigest() != s
	verdict("ZIP file", not wrong and z.stat().st_size < 2 << 30, f"{len(expected)} files read back, {z.stat().st_size / 1e6:.0f} MB, GitHub takes up to 2147 MB")
	(dest / f"{z.name}.sha256").write_text(f"{total(z)}  {z.name}\n", encoding="utf-8")
	shutil.copy(p / "SHA256SUMS", dest / "SHA256SUMS")
	shutil.copy(p / "SOURCE_ACCESS.md", dest / "SOURCE_ACCESS.md")
	src_files = canonical_source_files(dest)
	(dest / "SOURCES-SHA256SUMS").write_text(
		"".join(f"{total(x)}  {x.name}\n" for x in [*src_files, dest / "SOURCE_ACCESS.md"]),
		encoding="utf-8",
	)
	release_assets = [z, dest / f"{z.name}.sha256", dest / "SHA256SUMS", dest / "SOURCES-SHA256SUMS", dest / "SOURCE_ACCESS.md", *src_files]
	release_rows = [f"| `{x.name}` | {x.stat().st_size} | `{total(x)}` |" for x in release_assets]
	(dest / "RELEASE_NOTES.md").write_text(
		fill_in("RELEASE_NOTES.md", {
			"VERSION": VERSION,
			"COMMIT": package.name.rsplit("-", 1)[1],
			"ZIP_SIZE": f"{z.stat().st_size / 1e9:.1f} GB",
			"ASSET_COUNT": len(release_assets),
			"OTHER_ASSET_COUNT": len(release_assets) - 1,
			"RELEASE_FILES": "\n".join(release_rows),
		}),
		encoding="utf-8",
	)
	(dest / "audit.tsv").write_text("".join(f"{'PASS' if g else 'FAIL'}\t{a}\t{b}\n" for a, g, b in report), encoding="utf-8")


def listing():
	with open(O / "sources.tsv", encoding="utf-8") as f:
		return [z for z in csv.reader((l for l in f if not l.startswith("#")), delimiter="\t") if z]


def expected_sources():
	what = {d: w for d, _, _, _, w in listing()}
	what |= {f"NX2Phone-{VERSION}-source.tar.gz": "Source tree at the tag: program, services, patches for the kernel and the Java runtime, build scripts",
	         "linux-6.18.71-nx2phone.tar.xz": "Linux Kernel Library with all patches applied, as it was built (GPL-2.0)",
	         f"NX2Phone-{VERSION}-lineageos-manifest.xml": "All repositories of the official LineageOS package with their exact revisions"}
	return what


def canonical_source_files(dest):
	q = dest / "sources"
	what = expected_sources()
	missing = [d for d in what if not (q / d).is_file()]
	if missing:
		raise SystemExit("missing source archive(s) in sources/: " + ", ".join(missing))
	extra = sorted(p.name for p in q.iterdir() if p.name not in what)
	if extra:
		raise SystemExit("unexpected file(s) in sources/: " + ", ".join(extra))
	return [q / d for d in sorted(what)]


def check_source_archive_fresh(dest):
	"""If public_tree.sh exported dest/source, verify NX2Phone-<VERSION>-source.tar.gz matches current docs/release files."""
	if not (dest / "source/.git").exists():
		return
	src_tar = dest / f"sources/NX2Phone-{VERSION}-source.tar.gz"
	if not src_tar.is_file():
		return
	prefix = f"NX2Phone-{VERSION}/"
	watched = [
		"README.md",
		"BUILDING.md",
		"tools/release/publish.py",
		"tools/release/public_tree.sh",
		"tools/release/INSTRUCTIONS.txt",
		"tools/release/public/sources.tsv",
		"tools/release/public/README.md",
		"tools/release/public/RELEASE_NOTES.md",
		"tools/release/public/SOURCE_ACCESS.md",
		"tools/release/public/THIRD_PARTY_NOTICES.md",
		"tools/release/public/CHANGES.md",
	]
	img_dir = Q / "docs/images"
	if img_dir.is_dir():
		watched += sorted(str(p.relative_to(Q)) for p in img_dir.iterdir() if p.is_file())
	with tarfile.open(src_tar, "r:gz") as tf:
		members = {m.name: m for m in tf.getmembers() if m.isfile()}
		tar_imgs = sorted(n[len(prefix):] for n in members if n.startswith(prefix + "docs/images/"))
		cur_imgs = sorted(str(p.relative_to(Q)) for p in img_dir.iterdir() if p.is_file()) if img_dir.is_dir() else []
		if tar_imgs != cur_imgs:
			raise SystemExit(f"{src_tar.name} is stale (docs/images mismatch) — commit changes and re-run tools/release/public_tree.sh")
		for rel in watched:
			m = members.get(prefix + rel)
			if m is None or tf.extractfile(m).read() != (Q / rel).read_bytes():
				raise SystemExit(f"{src_tar.name} is stale ({rel} differs) — commit changes and re-run tools/release/public_tree.sh")


def source_page(package, dest):
	q, nro = dest / "sources", package / "SD/switch/NX2Phone/NX2Phone.nro"
	what = expected_sources()
	canonical_source_files(dest)
	check_source_archive_fresh(dest)
	lines = [f"| `{d}` | {(q / d).stat().st_size:,} | `{total(q / d)}` | {w} |" for d, w in what.items()]
	rev = [f"| {w} | `{p}` | `{s}` |" for _, a, p, s, w in listing() if a in ("lineage", "aosp")]
	return fill_in("SOURCE_ACCESS.md", {"VERSION": VERSION, "NRO_BYTES": f"{nro.stat().st_size:,}", "NRO_SHA": total(nro),
	                                       "COMMIT": package.name.rsplit("-", 1)[1], "SOURCES": "\n".join(lines), "REVISIONS": "\n".join(rev)})


def sources(package, dest, load):
	q = dest / "sources"
	q.mkdir(parents=True, exist_ok=True)
	missing = []
	here = [SOURCES / "sources"]
	for file_name, which, project, state, _ in listing():
		if which in ("nx2pc", "url") and not SHA256_RE.fullmatch(state):
			raise SystemExit(f"{file_name}: {which} entry requires a 64-hex SHA-256")
		z = q / file_name
		if not z.exists():
			for h in here:
				if which == "nx2pc" and (h / file_name).exists() and total(h / file_name) == state:
					subprocess.run(["cp", "--reflink=auto", h / file_name, z], check=True)
		local = SOURCES / project
		if z.exists() and which in ("nx2pc", "url") and total(z) != state:
			raise SystemExit(f"{file_name}: wrong checksum on disk")
		if not z.exists() and which == "lineage" and the_run("git", "-C", local, "cat-file", "-e", f"{state}^{{commit}}").returncode == 0:
			subprocess.run(["git", "-C", local, "archive", "--format=tar.gz", f"--prefix={project}-{state[:12]}/", "-o", z, state], check=True)
		if not z.exists() and load:
			url = {"lineage": f"https://github.com/LineageOS/{project}/archive/{state}.tar.gz",
			       "aosp": f"https://android.googlesource.com/{project}/+archive/{state}.tar.gz",
			       "nx2pc": f"https://github.com/EreCore/NX2PC/releases/download/v0.5.5/{file_name}",
			       "url": project}[which]
			part = pathlib.Path(f"{z}.part")
			subprocess.run(["curl", "-fsSL", "--retry", "2", "-A", "fetch", "-o", part, url], check=True)
			if which in ("nx2pc", "url") and total(part) != state:
				part.unlink(missing_ok=True)
				raise SystemExit(f"{file_name}: wrong checksum")
			os.replace(part, z)
		if not z.exists():
			missing.append(file_name)
	shutil.copy(SOURCES / "package/build-manifest.xml", q / f"NX2Phone-{VERSION}-lineageos-manifest.xml")
	k = q / "linux-6.18.71-nx2phone.tar.xz"
	if not k.exists():
		if the_run("git", "-C", Q / "kernel-tree/src", "status", "--porcelain").stdout.strip():
			raise SystemExit("There are changes in the kernel tree that are not a patch")
		subprocess.run(f'git -C "{Q}/kernel-tree/src" archive --prefix=linux-6.18.71-nx2phone/ patches | xz -T0 -6 > "{k}.part" && mv "{k}.part" "{k}"',
		               shell=True, check=True)
	return missing


def page(package, dest):
	"""the audit report: what the script found, and what was seen on the console and in the simulator"""
	z = dest / f"NX2Phone-{VERSION}.zip"
	t = [f"# NX2Phone {VERSION} release audit", "", f"**Local report** · {datetime.date.today():%d %B %Y} · EreCore (Dean Schroeder)", "",
	     f"Program and disk were built from revision `{package.name.rsplit('-', 1)[1]}`. The report is separate from the archive.", "",
	     "| Check | Result | Evidence |", "|---|---|---|"]
	for f in ("tests.tsv", "audit.tsv"):
		if (dest / f).exists():
			for l in (dest / f).read_text(encoding="utf-8").splitlines():
				how, name, evidence = l.split("\t")
				t.append(f"| {name} | {how} | {evidence} |")
	t += ["", "## Files", "", "| File | Bytes | SHA-256 |", "|---|---:|---|"]
	top_files = [z, dest / f"{z.name}.sha256", dest / "SHA256SUMS", dest / "SOURCES-SHA256SUMS", dest / "SOURCE_ACCESS.md"]
	for p in [*top_files, *canonical_source_files(dest)]:
		if p.is_file():
			t.append(f"| `{p.name}` | {p.stat().st_size:,} | `{total(p)}` |")
	(dest / "RELEASE_AUDIT_REPORT.md").write_text("\n".join(t) + "\n", encoding="utf-8")


def main():
	if len(sys.argv) < 3 or sys.argv[1] not in ("check", "package", "sources", "report"):
		raise SystemExit(__doc__)
	package = pathlib.Path(sys.argv[2]).resolve()
	if sys.argv[1] == "check":
		with tempfile.TemporaryDirectory(dir=package) as t:
			raise SystemExit(0 if verify(package, pathlib.Path(t))[0] else 1)
	dest = pathlib.Path(sys.argv[3]).resolve()
	dest.mkdir(parents=True, exist_ok=True)
	if sys.argv[1] == "report":
		return page(package, dest)
	if sys.argv[1] == "sources":
		missing = sources(package, dest, "--fetch" in sys.argv)
		print("all source archives are there" if not missing else "still missing: " + ", ".join(missing))
		return
	build_package(package, dest)
	print(datetime.datetime.now().strftime("%H:%M:%S"), dest)


if __name__ == "__main__":
	main()
