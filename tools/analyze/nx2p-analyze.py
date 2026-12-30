#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Read NX2Phone diagnostic runs and recover checks, measurements and crash context.
# Project maintainer: EreCore (Dean Schroeder)
import argparse
from collections import Counter, defaultdict
import errno
import json
import math
import mmap
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys

AREAS = ("00_preboot.log", "01_runtime_lkl.log", "02_syscalls_ipc.log", "03_gpu_hwaccel.log",
	"04_android_init_logcat.log", "99_crash_dump.log")
MASTER = "master.log"
HEAD = struct.Struct("<8s4I3Q2I4Q40s16s")
SLOT = struct.Struct("<6Q3I12s40s96s")
HEADER = re.compile(r"# NX2Phone (\S+) \| stage (\S+) \| run (\d{1,20}) \|")
LINE = re.compile(r"^\[\s*(\d{1,20}\.\d{1,9})]\s+#(\d{1,20})\s+([KNM])\s+(\S+)\s+(\S+)\s+(\S+)\s*(.*)")
FIELD = re.compile(r"(\w[\w.-]*)\s*=\s*(.+)")
PEAK = re.compile(r"\b(mem(?:ory)?|ram|heap|rss|sysres)[_ .-]*(?:used[_ .-]*)?(peak|peak_mib|high[_-]?water|hwm)"
	r"\b(?:\s*\((\w+)\))?[\s=:]+(\d+(?:\.\d+)?)\s*(GiB|MiB|KiB|bytes|B)?\b", re.I)
UNITS = {"b": 1, "bytes": 1, "kib": 1024, "mib": 1 << 20, "gib": 1 << 30}
NOT_MEASURED = "not measured"


def string(b):
	return b.partition(b"\0")[0].decode("utf-8", "replace")


def fnv(data):
	h = 0xcbf29ce484222325
	for byte in data:
		h = (h ^ byte) * 0x100000001b3 & 0xffffffffffffffff
	return h


def blackbox(path, run, stage, build, issues):
	snapshots = []
	try:
		if path.is_symlink() or not path.is_file():
			raise FileNotFoundError(path.name)
		with path.open("rb") as f:
			data = f.read(131073)
	except OSError as exc:
		issues.append(f"{path.name} is missing or cannot be read ({exc.strerror})")
		return None
	if len(data) != 131072:
		issues.append(f"size of the black box file {len(data)} B")
	for idx in range(2):
		buf = data[idx * 65536:(idx + 1) * 65536]
		try:
			if not any(buf):
				raise ValueError("empty")
			magic, v, head, size, n, seq, now, checksum, rid, line, mem, total, res, cap, ver, st = HEAD.unpack_from(buf)
			if (magic, v, head, size) != (b"NX2PBOX1", 1, HEAD.size, SLOT.size) or n > 128 or not seq:
				raise ValueError("unknown head")
			if (run and rid != run) or (build and string(ver) != build) or (stage and string(st) != stage):
				raise ValueError("another run")
			raw = buf[head:head + n * size]
			if len(raw) != n * size or fnv(raw) != checksum:
				raise ValueError("checksum or length")
			threads = []
			for key, since, pc, a, b, c, nr, calls, index, name, phase, op in SLOT.iter_unpack(raw):
				if key:
					threads.append(dict(index=index, thread=string(name), since_ns=since, phase=string(phase),
						op=string(op), pc=hex(pc), args=list(map(hex, (a, b, c))), syscall=nr, calls=calls))
			snapshots.append(dict(sequence=seq, ns=now, line=line, mem_used=mem, mem_total=total,
				sysres_used=res, sysres_total=cap, threads=threads, stage=string(st), build=string(ver), run=rid))
		except (ValueError, struct.error) as exc:
			issues.append(f"Blackbox {idx} {exc}")
	if not snapshots:
		issues.append("No valid state of the black box")
		return None
	last = max(snapshots, key=lambda x: x["sequence"])
	last["samples"] = [{k: s[k] for k in ("sequence", "mem_used", "sysres_used")} for s in snapshots]
	return last


def metric(text):
	match = FIELD.fullmatch(text)
	if not match:
		raise ValueError("RESULT")
	key, raw = match.groups()
	try:
		value, end = json.JSONDecoder().raw_decode(raw)
		unit = raw[end:].strip()
	except ValueError:
		value, unit = raw, ""
	if type(value) not in (int, float, str, bool) or (type(value) is float and not math.isfinite(value)):
		raise ValueError(key)
	return key, {"value": value, "unit": unit}


def human(m):
	if not m:
		return NOT_MEASURED
	v, u = m["value"], m.get("unit", "")
	if type(v) is bool:
		return "yes" if v else "no"
	if isinstance(v, (int, float)) and abs(v) < 1e30:
		for unit, denom in {"B": [("GiB", 1 << 30), ("MiB", 1 << 20), ("KiB", 1024)],
				"B/s": [("MiB/s", 1 << 20)], "ns": [("ms", 1000000), ("us", 1000)]}.get(u, []):
			if abs(v) >= denom:
				return f"{v / denom:.3f} {unit}"
	return f"{v} {u}".strip()


def decisions(values, stage):
	out = []
	def value(k):
		return values.get(k, {}).get("value")

	def decision(label, keys, assess, action):
		raw = [value(k) for k in keys]
		status = NOT_MEASURED
		if all(x is not None for x in raw):
			try:
				score = assess(*raw)
				status = score if isinstance(score, str) else ("good" if score else "bad")
			except TypeError:
				status = "not valid"
		out.append(dict(name=label, keys=keys, status=status, action=action,
			observed=", ".join(human(values.get(k)) for k in keys)))

	decision("Below 4 GiB", ["m2.free_total"],
		lambda x: "good" if x >= 3 << 30 else ("tight" if x >= 3 << 29 else "bad"),
		"Check the largest gap and the size that can be taken for the low window")
	decision("Mapping", ["m2.map_ok"], lambda x: x is True, "Low data addresses only after a mapping that worked")
	decision("Code", ["m2.exec_ok"], lambda x: x is True, "If it fails, put executable code high up")
	decision("Mappings", ["m3.count_max"], lambda x: x >= 2300, "If they get short, join libraries")
	decision("Time per mapping", ["m3.map_ns_avg"], lambda x: x < 1000000, "If it takes long, use fewer mappings")
	decision("Threads", ["m4.limit"], lambda x: x >= 128, "Subtract the system's reserve and park tasks that wait")
	decision("Waking p99", ["m4.wake_ns_p99"], lambda x: x < 200000, "Take the cost of a switch into account in the scheduler")
	regs = sorted({k for k in values if k.startswith("m4.regs_bad_")} | {"m4.regs_bad_x18", "m4.regs_bad_tpidr"})
	decision("Register", regs, lambda *xs: all(x == 0 for x in xs), "If it differs, save the register before the switch")
	decision("SD Flush p99", ["m5.append_flush_ns_p99"], lambda x: x < 30000000, "Limit slow flushes to critical lines")
	decision("Picture buffers", ["m8.image_share_ok", "m8.image_render_ok"], lambda a, b: a is True and b is True,
		"Without a copy if both work, otherwise the way with a copy")
	decision("Leaks", ["tally.leaks"], lambda x: x == 0, "Fix leaks before the next run")
	if stage == "S0X":
		for key in sorted(k for k in values if k.startswith("m1.")) or ["m1.*"]:
			decision(key, [key], lambda x: {"delivered": "good", "killed": "bad"}.get(x, "unknown"),
				"If killed or unknown, keep the explicit checks")
	return out


def errno_hit(phase, text):
	match = re.search(r"\berrno\s*[:= ]\s*(-?\d+|E[A-Z0-9_]+)", text)
	call = re.search(r"\b(?:sys(?:call)?|nr)[ =:#]+([a-zA-Z_0-9]+)", text)
	if not match:
		if not (call or phase.upper().startswith(("SYS", "LKL", "KERNEL", "BPF", "IPC"))):
			return None
		match = re.search(r"(?:\bret=|\brc=| = | -> )\s*(-\d+|-?E[A-Z0-9_]+|0xffff[0-9a-f]{12})\b", text, re.I)
	if not match:
		return None
	v = match[1].lstrip("-").upper()
	if len(v) > 30:
		return None
	if v.startswith("E"):
		name = v
	else:
		number = int(v, 16 if v.startswith("0X") else 10)
		if number >= 1 << 63:
			number = (1 << 64) - number
		if not 0 < number < 4096:
			return None
		name = errno.errorcode.get(number, str(number))
	return (call[1] if call else phase, name)


def symbols(addresses, paths, build, issues):
	if not addresses:
		return {}
	if not build or not paths:
		issues.append("No symbols without a build id or --elf")
		return {}
	matches = []
	for path in paths:
		try:
			with path.open("rb") as f:
				if f.read(4) != b"\x7fELF":
					continue
				with mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as data:
					if data.find(b"\0" + build.encode() + b"\0") >= 0:
						matches.append(path)
		except (OSError, ValueError) as exc:
			issues.append(f"ELF {path} {exc}")
	if len(matches) != 1 or not shutil.which("llvm-symbolizer"):
		issues.append(f"Symbols left out, {len(matches)} matching ELF files, or llvm-symbolizer is missing")
		return {}
	try:
		proc = subprocess.run(["llvm-symbolizer", "--no-inlines", "--relative-address", f"--obj={matches[0]}"],
			input="\n".join(sorted(addresses)) + "\n", capture_output=True, text=True, timeout=10, check=True)
		return dict(zip(sorted(addresses), proc.stdout.strip().split("\n\n"), strict=True))
	except (OSError, subprocess.SubprocessError, ValueError) as exc:
		issues.append(f"naming the addresses failed {exc}")
		return {}


def horizon(text):
	match = re.search(r"\b(?:ret|rc|result)=(0x[\da-f]+|\d+)\b", text, re.I)
	if match and len(match[1]) <= 18:
		rc = int(match[1], 16 if match[1].lower().startswith("0x") else 10)
		if 0x200 <= rc <= 0x3fffff:
			return f"{2000 + (rc & 0x1ff):04}-{(rc >> 9) & 0x1fff:04}"
	return None


def read_run(folder, elfs):
	issues, events, areas, dumps, findings = [], {}, set(), [], []
	addresses, meta = set(), {}
	for name in (MASTER, *AREAS):
		path = folder / name
		crash_body = finding_body = False
		try:
			if path.is_symlink() or not path.is_file():
				raise FileNotFoundError(name)
			with path.open("rb") as stream:
				for index, raw in enumerate(stream, 1):
					if len(raw) > 65536:
						issues.append(f"{name} line {index} too long")
						continue
					if not raw.endswith(b"\n"):
						issues.append(f"{name} line {index} cut off")
					line = raw.decode("utf-8", "replace").rstrip("\r\n")
					if "\ufffd" in line:
						issues.append(f"{name} line {index} is not valid UTF-8")
					if header := HEADER.match(line):
						current = dict(build=header[1], stage=header[2], run=int(header[3]))
						if meta and current != meta:
							issues.append(f"{name} another head")
							break
						meta = current
					if name == AREAS[-1]:
						if line.startswith("NX2Phone crash report "):
							crash_body = True
						if crash_body and re.match(r"^(NX2Phone crash report|time |cause |detail |phase |pc |lr |far |esr )", line):
							dumps.append(line[:512])
						addresses.update(re.findall(r"NX2Phone\+(0x[0-9a-fA-F]+)", line))
						if "end of report" in line:
							crash_body = False
					if name == AREAS[-1] and line.startswith("NX2Phone findings of the next start"):
						finding_body = True
						findings.append(line[:512])
						continue
					if finding_body and not line.startswith("==="):
						if line and not line.startswith("Project maintainer:"):
							findings.append(line[:512])
						continue
					finding_body = False
					if not line or line.startswith("#"):
						continue
					m = LINE.fullmatch(line)
					if not m:
						if not (name == AREAS[-1] and (crash_body or line.startswith("==="))):
							issues.append(f"{name} unknown line {index} {line[:100]}")
						continue
					n = int(m[2])
					record = (float(m[1]), *m.groups()[2:])
					if name != MASTER:
						areas.add(n)
						if n not in events:
							issues.append(f"{name} #{n} is missing in master.log")
					if n in events and (name == MASTER or events[n] != record):
						issues.append(f"{name} #{n} is there twice or differs")
					events.setdefault(n, record)
				if not stream.tell():
					issues.append(f"{name} is empty")
		except OSError as exc:
			issues.append(f"{name} is missing or cannot be read ({exc.strerror or exc})")
	if not meta:
		issues.append("the head of the log is missing")
	box = blackbox(folder / "98_blackbox.bin", meta.get("run"), meta.get("stage"), meta.get("build"), issues)
	if not meta and box:
		meta = {k: box[k] for k in ("run", "stage", "build")}
	if not meta:
		meta = dict(stage="?", build=None, run=None)
	counts, errors, checks, steps, pending = Counter(), Counter(), [], [], defaultdict(list)
	values, peaks, s0x, skips = {}, {}, [], []
	last, duration, closed = 0, 0, False
	for n, (time, cls, thread, phase, verb, text) in sorted(events.items()):
		if n != last + 1:
			issues.append(f"gap #{last + 1} to #{n - 1}")
		if n not in areas and (verb != "CRASH" or not dumps):
			issues.append(f"#{n} is missing in the files of the parts")
		last, duration = n, max(duration, time)
		item = dict(line=n, thread=thread, phase=phase, verb=verb, text=text)
		counts[verb] += 1
		if verb in ("FAIL", "ERROR", "CRASH", "FATAL", "WARN") or re.search(r"\b(?:BUG at|kernel panic|BUG:)", text, re.I):
			if verb == "FAIL":
				item["horizon"] = horizon(text)
			checks.append(item)
		if verb == "SKIP":
			skips.append(item)
		if verb in ("CRASH", "FATAL"):
			addresses.update(re.findall(r"NX2Phone\+(0x[0-9a-fA-F]+)", text))
		if verb == "LOST" or re.search(r"\b(?:lost|early_lost|write_errors|last_error)=(?!0\b)\S+", text):
			issues.append(f"#{n} lost data {text}")
		closed = phase == "LOG.CLOSE" and verb == "END"
		if closed and (m := re.search(r"\blines=(\d{1,20})", text)) and int(m[1]) != n:
			issues.append(f"The number of lines {m[1]} differs from the end #{n}")
		stack = pending[thread, phase]
		if verb == "START":
			stack.append(item)
		elif verb in ("OK", "FAIL"):
			start = stack.pop() if stack else {}
			if match := re.search(r"\bdt=(\d{1,20}(?:\.\d{1,9})?)ms", text):
				steps.append(dict(**item, ms=float(match[1]), start=start.get("text")))
		if verb == "RESULT":
			try:
				key, measurement = metric(text)
				values[key] = measurement
				if key.startswith(("m1.", "m7.", "m9.")) or (meta["stage"] == "S0X" and
					measurement["value"] in ("delivered", "killed", "unknown")):
					s0x.append(dict(**item, key=key, **measurement))
			except (ValueError, RecursionError):
				issues.append(f"RESULT #{n} cannot be read")
		if verb != "RESULT" and meta["stage"] == "S0X":
			for key, result in re.findall(r"\b(m[179]\.[\w.-]+)\s*[=:]\s*(delivered|killed|unknown)\b", text):
				s0x.append(dict(**item, key=key, value=result))
				values[key] = {"value": result, "unit": ""}
		if hit := errno_hit(phase, text):
			errors[hit] += 1
		peak_text = re.sub(r"\b(RAM|heap|rss|mem|sysres):\s*used=[^,]+,\s*peak=", r"\1_peak=", text, flags=re.I)
		for what, kind, before, number, unit in PEAK.findall(peak_text):
			unit = unit or before or ("MiB" if kind.lower().endswith("mib") else "")
			k = what.lower() + ("_bytes" if unit.lower() in UNITS else "_unit_unknown")
			peaks[k] = max(peaks.get(k, 0), float(number) * UNITS.get(unit.lower(), 1))
	if not closed:
		issues.append("No regular end")
	path = folder / "environment.json"
	if path.exists() or meta["stage"] == "S0":
		try:
			if path.is_symlink():
				raise ValueError("Symlink")
			env = json.loads(path.read_text(encoding="utf-8"))
			if not isinstance(env, dict) or any(env.get(k) != v for k, v in meta.items()):
				raise ValueError("another run")
			if env.get("values_not_kept"):
				issues.append(f"Dropped measurements {env['values_not_kept']}")
			if not isinstance(env.get("values"), dict):
				raise ValueError("values")
			for key, m in env["values"].items():
				if not isinstance(m, dict) or type(m.get("value")) not in (bool, int, float, str):
					raise ValueError(key)
				if not isinstance(m.get("unit", ""), str) or (type(m["value"]) is float and not math.isfinite(m["value"])):
					raise ValueError(key)
				m = {"value": m["value"], "unit": m.get("unit", "")}
				if key in values and values[key] != m:
					issues.append(f"{key} contradicts RESULT")
				if key not in values and key.startswith(("m1.", "m7.", "m9.")):
					s0x.append(dict(key=key, **m))
				values.setdefault(key, m)
		except (OSError, ValueError, RecursionError) as exc:
			issues.append(f"environment.json is missing or cannot be read ({exc})")
	if box:
		for k in ("mem_used", "sysres_used"):
			peaks[k + "_sample_max_bytes"] = max(s[k] for s in box["samples"])
	open_steps = sorted((x for stack in pending.values() for x in stack), key=lambda x: x["line"])
	limits = {k: v for k, v in values.items() if k.startswith("env.") or k in
		("m2.free_total", "m2.free_largest", "m3.count_max", "m4.limit", "m4.created", "m5.card_free", "m5.card_total")}
	syms = symbols(addresses, elfs, meta["build"], issues)
	return dict(**meta, folder=folder.name, seconds=duration, end_seen=closed,
		clean=closed and not (dumps or counts["CRASH"] or counts["FATAL"]), counts=dict(counts),
		issues=issues, checks=checks, skipped=skips, last_start=open_steps[-1] if open_steps else None,
		blackbox=box, slowest=sorted(steps, key=lambda x: -x["ms"])[:10], limits=limits, peaks=peaks,
		errnos=[dict(call=c, errno=e, count=n) for (c, e), n in errors.most_common()],
		crash=dumps, findings=findings, symbols=syms, s0x=s0x, values=values,
		decisions=decisions(values, meta["stage"]) if values or meta["stage"] in ("S0", "S0X") else [])


def row(x):
	return f"#{x['line']} {x['thread']} {x['phase']} {x['verb']} {x['text']}" + (
		" (Horizon " + x["horizon"] + ")" if x.get("horizon") else "")


def report(runs, full=False):
	lines = ["# NX2Phone Diagnose", "", "Project maintainer: EreCore (Dean Schroeder)"]
	for r in runs:
		count = r["counts"]
		state = "clean" if r["clean"] else ("crash reported" if r["end_seen"] else "broken off")
		source = human(r["values"].get("env.program_id"))
		if source.startswith("sim:"):
			source = "Simulation " + source
		lines.extend(["", f"## {r['folder']} | {r['stage']} | {r['build']} | {r['seconds']:.3f} s | {state}",
			"", " / ".join(f"{v} {count.get(v, 0)}" for v in ("FAIL", "WARN", "ERROR", "FATAL", "CRASH", "SKIP"))])
		if r["issues"]:
			lines.append(f"- {len(r['issues'])} notes on completeness and evaluation")
			for issue in (r["issues"] if full else r["issues"][:5]):
				lines.append(f"  - {issue}")
		if r["last_start"] and not r["clean"]:
			lines.append("- Last open step " + row(r["last_start"]))
		if (full or not r["clean"]) and r["blackbox"]:
			box = r["blackbox"]
			lines.append(f"- Black box {box['sequence']} at line {box['line']}, {box['ns'] / 1e9:.3f} s")
			for t in box["threads"]:
				lines.append(f"  - {t['thread']} [{t['index']}] {t['phase']} {t['op']} | PC {t['pc']} | "
					f"Syscall {t['syscall']} ({', '.join(t['args'])}), {t['calls']} calls")
		for x in r["checks"] + (r["skipped"] if full else []):
			if full or x["verb"] != "WARN":
				lines.append("- " + row(x))
		for x in r["crash"]:
			lines.append("- " + x)
		if r["findings"]:
			lines.append("- What the next start found")
			lines.extend("  - " + x for x in r["findings"])
		for addr, sym in r["symbols"].items():
			lines.append("- " + addr + " " + sym.replace("\n", " "))
		negative = [k for k, v in r["values"].items() if k.endswith("ok") and v["value"] is False]
		if negative:
			lines.append("- Negative Checks " + ", ".join(negative))
		if r["s0x"] or r["stage"] == "S0X":
			lines.append("- S0X " + (", ".join(x["key"] + "=" + human(x) for x in r["s0x"]) or NOT_MEASURED))
		if r["errnos"]:
			lines.append("- errno " + ", ".join(f"{x['call']} {x['errno']} ({x['count']})" for x in r["errnos"]))
		if r["limits"]:
			keys = ("env.mem_total", "env.heap_free", "m2.free_total", "m2.free_largest",
				"m3.count_max", "m4.limit", "m5.card_free")
			lines.append("- Environment " + source + " | " + " | ".join(
				k + " " + human(r["limits"][k]) for k in keys if k in r["limits"]))
		for sample in (False, True):
			items = [k + " " + human(dict(value=v, unit="B" if k.endswith("_bytes") else "unit unknown"))
				for k, v in r["peaks"].items() if ("_sample_" in k) == sample]
			lines.append(("- Samples of the black box " if sample else "- Memory peaks ") + (", ".join(items) or NOT_MEASURED))
		if full:
			if r["slowest"]:
				lines.extend(["", "### Slowest steps", ""])
				for x in r["slowest"]:
					lines.append(f"- {x['ms']:.3f} ms {x['phase']} {x.get('start') or x['text']}")
			if r["values"]:
				lines.extend(["", "| Measurement | Value |", "|---|---|"])
				for k, v in sorted(r["values"].items()):
					lines.append(f"| {k} | {human(v).replace('|', '/')} |")
			if r["decisions"]:
				lines.extend(["", "| Decision | Measurement | Verdict | What follows |", "|---|---|---|---|"])
				for d in r["decisions"]:
					lines.append(f"| {d['name']} | {d['observed']} | {d['status']} | {d['action']} |")
	return "\n".join(lines) + "\n"


def main(argv=None):
	p = argparse.ArgumentParser(description="Reads a diagnosis folder of NX2Phone")
	p.add_argument("folder", type=Path)
	p.add_argument("--run", type=int)
	p.add_argument("--elf", action="extend", nargs="+", type=Path, default=[])
	p.add_argument("--json", action="store_true")
	p.add_argument("--details", action="store_true")
	p.add_argument("--write", type=Path, metavar="FOLDER")
	a = p.parse_args(argv)
	try:
		root = a.folder.resolve(strict=True)
		for old in (root / "NX2Diagnostics/NX2Phone", root / "NX2Phone"):
			if old.is_dir() and not old.is_symlink():
				root = old
				break
		if not root.is_dir():
			raise ValueError("Not a folder")
		folders = [root] if root.name.startswith("run-") or (root / MASTER).exists() else sorted(
			d for d in root.glob("run-*") if not d.is_symlink() and d.is_dir())
		if a.run is not None:
			folders = [d for d in folders if re.match(rf"run-0*{a.run}(?:-|$)", d.name)]
		if not folders:
			raise ValueError("No runs that fit")
		runs = [read_run(d, a.elf) for d in folders]
		data = json.dumps({"schema": 1, "runs": runs}, ensure_ascii=False, indent=2, allow_nan=False)
		if a.write:
			dest = a.write.resolve()
			if dest.is_relative_to(root):
				raise ValueError("The output has to be outside of the source data")
			dest.mkdir(exist_ok=True, parents=True)
			for name, payload in (("ANALYSIS.md", report(runs, True)), ("ANALYSIS.json", data + "\n")):
				if (dest / name).is_symlink():
					raise ValueError("A symlink is refused as output")
				(dest / name).write_text(payload, encoding="utf-8")
		print(data if a.json else report(runs, a.details).rstrip())
		return 0
	except (OSError, ValueError, RuntimeError) as exc:
		print(f"FAIL {exc}", file=sys.stderr)
		return 2


if __name__ == "__main__":
	sys.exit(main())
