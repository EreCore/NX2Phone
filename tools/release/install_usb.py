#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Brings a package of package.sh to the console's memory card, connected by USB (MTP).
Project maintainer: EreCore (Dean Schroeder)

  install_usb.py <package folder> [dev] [release]     default: both editions
  install_usb.py --ahead <package folder> [...]       only puts the large files (disk/) there under new names
  install_usb.py --logs <target folder>         only gets the logs that are not on the PC yet

What is the same already, by the list on the card, is read back and compared, and stays as it is then. Everything
else first comes to the card under a new name and is checked the same way. Only when every file is right the
names are swapped. If something goes wrong with that, the old files get their names back: the console
always has one whole version. data.* is the user's data. What is there of it is never touched; only an
edition that is not on the card yet gets the empty ones from the package.
"""
import hashlib, pathlib, re, subprocess, sys, tempfile, time

CARD = "mtp:/Nintendo Switch 2/SD Card/"
NEW, OLD = ".new", ".alt"
MEMO = pathlib.Path.home() / ".cache/nx2phone/install"      # what is on the card under a new name and checked
KEY = pathlib.Path.home() / ".config/nx2phone/key"
EDITIONS = {"dev": "NX2Phone-Dev", "release": "NX2Phone"}


def say(text):
	print(time.strftime("%H:%M:%S"), text, flush=True)


def kio(*a, time_=60):
	p = subprocess.run(["kioclient", "--noninteractive", *map(str, a)], text=True, capture_output=True, timeout=time_)
	if p.returncode:
		raise OSError(f"kioclient {' '.join(map(str, a))}: {(p.stderr or p.stdout).strip()[-300:]}")
	return p.stdout


def contents(folder):
	try:
		return {z.rstrip("/") for z in kio("ls", CARD + folder).splitlines()} - {".", "..", ""}
	except OSError:
		return None


def checksum(file_name):
	with open(file_name, "rb") as f:
		return hashlib.file_digest(f, "sha256").hexdigest()


def names(folder):
	n = contents(folder)
	if n is None:
		raise OSError(f"{folder} cannot be read on the card")
	return n


def create(folder):
	"""creates a folder on the card, with those above it: as a copy of an empty one"""
	parts = folder.strip("/").split("/")
	for i in range(1, len(parts) + 1):
		if contents("/".join(parts[:i])) is None:
			with tempfile.TemporaryDirectory() as t:
				empty = pathlib.Path(t) / parts[i - 1]
				empty.mkdir()
				kio("copy", empty, CARD + "".join(x + "/" for x in parts[:i - 1]))
			names("/".join(parts[:i]))


def upload(source, dest, temp):
	"""copies under a new name, reads back, compares. It remembers what is up there and checked."""
	n_bytes, t = source.stat().st_size, time.monotonic()
	memo = MEMO / hashlib.sha256(dest.encode()).hexdigest()
	total = checksum(source)
	if (dest + NEW).rsplit("/", 1)[1] in names(dest.rsplit("/", 1)[0]):
		if memo.exists() and memo.read_text() == total:
			say(f"  {dest}: is there already, and checked")
			return
		kio("remove", CARD + dest + NEW)
	memo.unlink(missing_ok=True)
	kio("copy", source, CARD + dest + NEW, time_=120 + n_bytes // 4_000_000)
	back = temp / "back"
	back.unlink(missing_ok=True)
	kio("copy", CARD + dest + NEW, back, time_=120 + n_bytes // 4_000_000)
	if checksum(back) != total:
		raise OSError(f"{dest}: there is something else on the card")
	back.unlink()
	MEMO.mkdir(parents=True, exist_ok=True)
	memo.write_text(total)
	say(f"  {dest}: {n_bytes / 1e6:.0f} MB checked, {2 * n_bytes / 1e6 / (time.monotonic() - t):.0f} MB/s")


def directory(file_name):
	return {z.split(None, 2)[2]: z.split()[0] for z in file_name.read_text().splitlines()}


def keeps(dest, files, temp):
	"""what is on the card and exactly so in the package: by its list, and then every byte"""
	if "manifest.sha256" not in (contents(dest) or ()):
		return set()
	card, back, same = temp / "list", temp / "back", set()
	card.unlink(missing_ok=True)
	kio("copy", CARD + dest + "/manifest.sha256", card)
	card = directory(card)
	for n, p in files.items():
		folder, _, file_name = f"{dest}/{n}".rpartition("/")
		if n not in card or file_name not in (contents(folder) or ()) or card[n] != (total := checksum(p)):
			continue
		t, n_bytes = time.monotonic(), p.stat().st_size
		back.unlink(missing_ok=True)
		kio("copy", f"{CARD}{dest}/{n}", back, time_=120 + n_bytes // 4_000_000)
		if checksum(back) == total:
			same.add(n)
			say(f"  {dest}/{n}: unchanged, {n_bytes / 1e6:.0f} MB read back and the same, {n_bytes / 1e6 / (time.monotonic() - t):.0f} MB/s")
		else:
			say(f"  {dest}/{n}: NOT any more what the list says, it is copied again")
		back.unlink()
	return same


def rename(folder, from_, to_):
	kio("move", CARD + folder + "/" + from_, CARD + folder + "/" + to_)
	da = names(folder)
	if to_ not in da or from_ in da:
		raise OSError(f"{folder}/{from_} cannot be renamed")


def edition(package, name, temp, ahead=False):
	root = package / "SD/switch" / name
	dest = f"switch/{name}"
	files = {str(p.relative_to(root)): p for p in sorted(root.rglob("*")) if p.is_file()}
	if name == "NX2Phone-Dev":
		files["bridge/key"] = KEY
	if any(z.split()[0] != checksum(root / z.split(None, 2)[2]) for z in (root / "manifest.sha256").read_text().splitlines()):
		raise OSError(f"{root}: does not match its manifest.sha256")
	before = contents(dest + "/disk") or set()
	data = sorted(n for n in before if re.fullmatch(r"data\.\d{3}", n))     # not our data.000.new of --ahead
	if data:       # the user's data stays as it is
		files = {n: p for n, p in files.items() if not n.startswith("disk/data.")}
		say(f"{name}: the data that is there stays ({', '.join(data)})")
	else:
		say(f"{name}: not on the card yet, gets empty data")
	if not ahead:
		fixed = keeps(dest, files, temp)
		files = {n: p for n, p in files.items() if n not in fixed}
	places = [((dest + "/" + n).rsplit("/", 1)) for n in files]
	for o in sorted({o for o, _ in places}):
		create(o)
	for folder, n in places:              # last time the connection broke in the middle of the swap: first the old version again
		da = names(folder)
		if n + OLD in da:
			if n in da:
				if n + NEW in da:
					kio("remove", f"{CARD}{folder}/{n}{NEW}")
				rename(folder, n, n + NEW)
			rename(folder, n + OLD, n)
			say(f"  {folder}/{n}: brought back from last time")
	for n, p in files.items():
		if not ahead or n.startswith("disk/"):
			upload(p, f"{dest}/{n}", temp)
	if ahead:
		say(f"{name}: the large files are ready, the version before is still in use")
		return
	say(f"{name}: everything is there and checked, now the names are swapped")
	finished, saved = [], []
	try:
		for folder, n in places:
			if n in names(folder):
				rename(folder, n, n + OLD)
				saved.append((folder, n))
			rename(folder, n + NEW, n)
			finished.append((folder, n))
	except BaseException:
		say(f"{name}: broken off, the old files get their names back")
		for folder, n in finished:
			rename(folder, n, n + NEW)
		for folder, n in saved:
			rename(folder, n + OLD, n)
		raise
	for folder, n in places:
		if n not in names(folder):
			raise OSError(f"{folder}/{n} is missing at the end")
	if not {"root.000", "data.000"} <= names(dest + "/disk"):
		raise OSError(f"{name}: it does not start without root.000 and data.000")
	for folder, n in saved:
		kio("remove", f"{CARD}{folder}/{n}{OLD}")
	if "start.lst" in before:           # read by the version before, today that is in start.pak
		kio("remove", f"{CARD}{dest}/disk/start.lst")
	say(f"{name}: done. On the card: {', '.join(sorted(names(dest)))}; disk: {', '.join(sorted(names(dest + '/disk')))}")


def logs(dest):
	dest.mkdir(parents=True, exist_ok=True)
	da = contents("NX2Diagnostics/NX2Phone") or set()
	fresh = sorted(n for n in da if n.startswith("run-") and not (dest / n).exists())
	for n in fresh:
		kio("copy", f"{CARD}NX2Diagnostics/NX2Phone/{n}", dest / n, time_=600)
		say(f"got the log {n}")
	if not fresh:
		say("no new logs")


def main():
	if len(sys.argv) < 2:
		raise SystemExit(__doc__)
	if contents("") is None:
		raise SystemExit("The console is not there by MTP: plug in the USB cable and open the USB transfer on it.")
	if sys.argv[1] == "--logs":
		return logs(pathlib.Path(sys.argv[2]))
	ahead = sys.argv[1] == "--ahead"
	package, *what = sys.argv[1 + ahead:]
	package, what = pathlib.Path(package).resolve(), what or ["dev", "release"]
	with tempfile.TemporaryDirectory(dir=package) as t:       # /tmp is too small for a gigabyte
		for a in what:
			edition(package, EDITIONS[a], pathlib.Path(t), ahead)


if __name__ == "__main__":
	main()
