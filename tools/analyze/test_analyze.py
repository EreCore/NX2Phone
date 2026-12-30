#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Exercise actual probe and logger runs, then damage independent copies.
# Project maintainer: EreCore (Dean Schroeder)
import json
import os
from pathlib import Path
import runpy
import shutil
import subprocess
import sys
import tempfile
import unittest

TOOL = Path(__file__).with_name("nx2p-analyze.py").resolve()
ROOT = TOOL.parents[2]
MODULE = runpy.run_path(str(TOOL))
read = MODULE["read_run"]


class Runs(unittest.TestCase):
	@classmethod
	def setUpClass(cls):
		cls.temp = tempfile.TemporaryDirectory()
		cls.addClassCleanup(cls.temp.cleanup)
		cls.base = Path(cls.temp.name)
		cls.src = cls.base / "s0"
		cls.src.mkdir()
		cls.elf = ROOT / "build-host/diag/test_log"
		subprocess.run([ROOT / "build-host/probes/NX2Phone-S0", cls.src], env={**os.environ, "NX2P_KEYS": "+"},
			check=True, timeout=30, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
		cls.good = next(cls.src.glob("run-*"))
		cls.dump = cls.base / "crash"
		cls.dump.mkdir()
		subprocess.run([cls.elf, cls.dump, "crash"], check=True, timeout=10, stdout=subprocess.DEVNULL)
		cls.crash = next(cls.dump.glob("run-*"))

	def setUp(self):
		self.path = self.base / self._testMethodName / self.good.name
		shutil.copytree(self.good, self.path)
		self.master = self.path / "master.log"

	def read(self):
		return read(self.path, [])

	def assertIssue(self, msg):
		self.assertIn(msg, "\n".join(self.read()["issues"]))

	def test_real(self):
		run = self.read()
		self.assertEqual(run["issues"], [])
		self.assertTrue(run["clean"])
		self.assertEqual(run["values"]["tally.leaks"]["value"], 0)
		self.assertEqual(len(run["slowest"]), 10)
		self.assertGreater(len(run["blackbox"]["threads"]), 0)

	def test_cli(self):
		dest = self.base / "result"
		cmd = [sys.executable, TOOL, self.src, "--run", "1", "--json", "--write", dest]
		raw = subprocess.check_output(cmd)
		self.assertEqual(json.loads(raw), json.loads((dest / "ANALYSIS.json").read_text()))
		self.assertIn("m4.limit", (dest / "ANALYSIS.md").read_text())

	def test_empty(self):
		empty = self.base / "empty"
		empty.mkdir()
		p = subprocess.run([sys.executable, TOOL, empty], capture_output=True)
		self.assertEqual(p.returncode, 2)
		self.assertIn(b"FAIL", p.stderr)

	def test_cut(self):
		self.master.write_bytes(self.master.read_bytes()[:-80])
		self.assertIssue("cut off")

	def test_missing_row(self):
		for log in self.path.glob("*.log"):
			log.write_bytes(b"".join(x for x in log.read_bytes().splitlines(True) if b"#000006 " not in x))
		self.assertIssue("gap #6")

	def test_recover(self):
		self.master.unlink()
		r = self.read()
		self.assertIn("m4.limit", r["values"])
		self.assertIssue("master.log is missing")

	def test_missing_area(self):
		(self.path / "01_runtime_lkl.log").unlink()
		self.assertIssue("01_runtime_lkl.log is missing")
		self.assertIssue("is missing in the files of the parts")

	def test_unknown(self):
		with self.master.open("a") as f:
			f.write("unexpected\n")
		self.assertIssue("unknown line")

	def test_snapshots(self):
		path = self.path / "98_blackbox.bin"
		b = bytearray(path.read_bytes())
		seq = self.read()["blackbox"]["sequence"]
		b[(seq & 1) * 65536 + 145] ^= 0x80
		path.write_bytes(b)
		self.assertIssue("checksum")
		self.assertEqual(self.read()["blackbox"]["sequence"], seq - 1)
		b[((seq & 1) ^ 1) * 65536 + 145] ^= 1
		path.write_bytes(b)
		self.assertIsNone(self.read()["blackbox"])
		self.assertIssue("No valid")

	def test_mismatch(self):
		p = self.path / "environment.json"
		p.write_text('{"run":0,"values":{}}')
		self.assertIssue("another run")
		self.assertIn("m4.limit", self.read()["values"])

	def test_crash(self):
		r = read(self.crash, [self.elf])
		self.assertEqual(r["counts"]["CRASH"], 2)
		self.assertFalse(r["clean"])
		self.assertTrue(r["crash"])
		self.assertEqual(r["last_start"]["phase"], "T.CRASH")
		if shutil.which("llvm-symbolizer"):
			self.assertTrue(any("test_log" in s for s in r["symbols"].values()), r["symbols"])
		self.assertFalse(read(self.crash, [Path(sys.executable)])["symbols"])

	def test_damage_and_measurements(self):
		# Explicit parser inputs only. These values never enter device reports.
		for log in self.path.glob("*.log"):
			raw = log.read_text().replace("| stage S0 |", "| stage S0X |")
			items = (("RESULT", 'm1.read="killed"'), ("RESULT", "m1.read=delivered"), ("RESULT", "m1.write=unknown"),
				("FAIL", "ret=0x4a8 dt=1.200ms"), ("INFO", "pid 1 sys 63 (0,0) = -14"), ("INFO", "sys 63 errno=14"),
				("INFO", "RAM: used=4 MiB, peak=7 MiB, free=9 MiB"), ("START", "unfinished"))
			if log.name in ("master.log", "03_gpu_hwaccel.log"):
				for i, (kind, msg) in enumerate(items, start=1000):
					raw += f"[ 10.001000] #{i:06} K main SYS {kind} {msg}\n"
			log.write_text(raw)
		r = self.read()
		self.assertFalse(r["end_seen"])
		self.assertEqual(r["last_start"]["text"], "unfinished")
		self.assertEqual(r["peaks"]["ram_bytes"], 7 << 20)
		self.assertEqual(r["errnos"], [{"call": "63", "errno": "EFAULT", "count": 2}])
		self.assertEqual(r["checks"][-1]["horizon"], "2168-0002")
		self.assertEqual([x["value"] for x in r["s0x"] if x["key"].startswith("m1.")], ["killed", "delivered", "unknown"])

	def test_decisions(self):
		values = {k: {"value": v} for k, v in {"m2.free_total": 3 << 29, "m2.map_ok": True, "m2.exec_ok": True,
			"m3.count_max": 2300, "m3.map_ns_avg": 1000000, "m4.limit": 128, "m4.wake_ns_p99": 200000,
			"m4.regs_bad_x18": 0, "m4.regs_bad_tpidr": 0, "m4.regs_bad_fp": 0, "m5.append_flush_ns_p99": 30000000,
			"m8.image_share_ok": True, "m8.image_render_ok": False, "m1.read": "killed", "tally.leaks": 0}.items()}
		rows = MODULE["decisions"](values, "S0X")
		self.assertEqual([x["status"] for x in rows], ["tight", "good", "good", "good", "bad",
			"good", "bad", "good", "bad", "bad", "good", "bad"])
		self.assertTrue(all(x["status"] == "not measured" for x in MODULE["decisions"]({}, "S0")))


if __name__ == "__main__":
	unittest.main()
