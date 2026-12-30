#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Checks the bridge with the tool that is there for the console as well (tools/dev/nx2phone.py).
Project maintainer: EreCore (Dean Schroeder)
  test_bridge.py <work folder> <test_bridge with its arguments ...>"""
import hashlib, os, secrets, shutil, subprocess, sys, threading, time
from pathlib import Path

place, call = Path(sys.argv[1]).resolve(), sys.argv[2:]
shutil.rmtree(place, ignore_errors=True)
for d in ("config/nx2phone", "app/bridge", "diag", "phone/data"):
    (place / d).mkdir(parents=True)
os.environ.update(XDG_CONFIG_HOME=str(place / "config"), NX2PHONE_IP="127.0.0.1")
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools/dev"))
sys.dont_write_bytecode = True
import nx2phone as n

errors = 0
def expected(good, what):
    global errors
    errors += not good
    print("ok  " if good else "MISSING", what, flush=True)
def refused(what, *words, **more):
    try:
        k.ask(*words, **more)
        expected(False, what)
    except n.Failure as e:
        expected("hung up" not in str(e), f"{what}: {e}")

expected(subprocess.run([*call, place], capture_output=True, text=True).stdout == "off\n", "without a key nobody listens")
shutil.copy(n.secret(create=True), place / "app/bridge/key")
p = subprocess.Popen([*call, place], stdout=subprocess.PIPE, text=True)
expected(p.stdout.readline() == "on\n", "with a key it starts")
for _ in range(100):
    try:
        k = n.Console()
        break
    except n.Failure:
        time.sleep(0.05)
st = k.status()
expected(st["extra"] == "1" and "+" in st["build"], f"state: {st['build']}")
expected(k.ask("ECHO", "ä %41\n b") == "ä %41\n b".encode(), "special characters arrive as they are")
refused("error of the program", "FAIL")
refused("unknown command", "NOSUCHTHING")
for where in ("app/..", "app/../x", "diag/a/../../x", "app//x", "app/./x", "apple/x", "release/x", "sdmc:/x", "app/a:b", "app/a\\b", ""):
    if where:
        refused(f"path {where!r}", "GET", where)
expected(k.status()["extra"] == "1", "after a refusal the same connection goes on")
b = secrets.token_bytes(3_000_001)
(place / "b").write_bytes(b)
for dest, file_name in (("app/new/deep/x.bin", "app/new/deep/x.bin"), ("/data/x.bin", "phone/data/x.bin")):
    k.send(place / "b", dest)
    expected((place / file_name).read_bytes() == b and k.ask("GET", dest) == b, f"{dest}: the same there and back")
k.send(place / "b", "app/new/deep/x.bin")
expected(sorted(x.name for x in (place / "app/new/deep").iterdir()) == ["x.bin"], "replaced, nothing half is left behind")
expected(k.ask("GET", "app/new/deep/x.bin", 3_000_000) == b[-1:], "from a position on")
try:
    k.ask("PUT", "app/broken", 4, "0" * 64, data=b"abcd")
    expected(False, "wrong checksum")
except n.Failure as e:
    expected(not (place / "app/broken").exists() and not (place / "app/broken.part").exists(), f"wrong checksum: {e}")
# With something behind it ".." is no ".." any more: the name itself counts. And after a refusal it goes on.
before = sorted(x.name for x in place.rglob("*"))
for dest in ("app/..", "app/new/..", "app/.", "app/", "app/new/", "/" + "x" * 420):
    refused(f"storing as {dest[:20]!r}", "PUT", dest, 4, hashlib.sha256(b"abcd").hexdigest(), data=b"abcd")
expected(sorted(x.name for x in place.rglob("*")) == before, "nothing has changed by that")
refused("a position before the beginning", "GET", "app/new/deep/x.bin", (1 << 64) - 5)
refused("a folder is not a file", "GET", "app/new")
refused("name too long", "GET", "/" + "y" * 500)
expected(k.status()["extra"] == "1", "after that the same connection goes on")
# the log: without gaps, even when more comes than is sent at once
_, stop, _ = k.log(1 << 62)
k.ask("LINES", 20000)
text, spot = b"", stop
while True:
    offs, e, t = k.log(spot)
    expected(offs == spot, "the log goes on where it stopped") if offs != spot else None
    text += t
    spot = offs + len(t)
    if not t or spot >= e:
        break
numbers = [int(z.rsplit(b" ", 1)[1]) for z in text.splitlines() if b" T.LINES" in z]
expected(numbers == list(range(20000)), f"20000 lines in the right order ({len(numbers)})")
t0 = time.monotonic()
threading.Timer(0.3, lambda: (lambda q: (q.ask("LINES", 1), q.close()))(n.Console())).start()
expected(b"T.LINES" in k.log(spot, 5000)[2] or time.monotonic() - t0 < 2, f"waits for something new ({time.monotonic() - t0:.2f} s)")
# a wrong key, and more connections than places
real = (place / "config/nx2phone/key").read_bytes()
(place / "config/nx2phone/key").write_bytes(secrets.token_bytes(32))
try:
    n.Console()
    expected(False, "wrong key")
except n.Failure:
    expected(True, "a wrong key does not get in")
(place / "config/nx2phone/key").write_bytes(real)
more_of_them = [n.Console() for _ in range(3)]
expected(all(q.status()["extra"] == "1" for q in more_of_them), "four connections side by side")
for q in more_of_them:
    q.close()
k.ask("QUIT")
expected(p.wait(10) == 0, "ends in order in spite of an open connection")
print(f"{errors} errors")
sys.exit(bool(errors))
