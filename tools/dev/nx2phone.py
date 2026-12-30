#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""NX2Phone Dev from the PC: live log, screen, control, files, a new version.
Project maintainer: EreCore (Dean Schroeder)

Start NX2Phone Dev on the console, there is nothing more to do there. The PC finds
it by itself in the same Wi-Fi. It needs the key that both share: it is here in
~/.config/nx2phone/key and on the memory card in switch/NX2Phone-Dev/bridge/key,
"nx2phone.py makekey" creates it.

  nx2phone.py status                     version, memory, pictures, threads
  nx2phone.py log [-f] [-g PATTERN]      the log of this run; -f: follows it, also over restarts
  nx2phone.py wait PATTERN [SECONDS]     until a line matches, also one from before (default 60)
  nx2phone.py picture FILE.png [DIVISOR] what the screen shows
  nx2phone.py tap X Y [MS]               swipe X0 Y0 X1 Y1 [MS]        (picture 1280x720)
  nx2phone.py button A|B|UP|PLUS+A [MS]  press HOME|BACK|RECENT|ENTER|<number>
  nx2phone.py turn 0|1|2|3|-1            input 0|1|2 (controller, touch, both)
  nx2phone.py sh [-t SECONDS] COMMAND    in the phone, as root
  nx2phone.py memory | cores [MS] | threads | record on/off | programs | maps PID
  nx2phone.py ls app|diag/...            get SOURCE TARGET             put SOURCE TARGET
                                         (app/..., diag/... on the card, /... in the phone)
  nx2phone.py install FILE.apk           right now, without a restart
  nx2phone.py new FILE.nro               install a new version and start it
  nx2phone.py release NX2Phone.nro       replaces the program of the release version beside it, its data stays
  nx2phone.py update PACKAGE             a whole package without a cable: both versions, with what is new on the disk
  nx2phone.py verify                     compare each file of both versions on the card with its list
  nx2phone.py restart | quit
  nx2phone.py makekey                    create the key if there is none yet
  nx2phone.py mcp                        as an MCP server for Claude (stdin/stdout)

NX2PHONE_IP=<address>: do not search, connect there (simulator: 127.0.0.1).
Encrypted with TLS 1.2 (ECDHE-PSK, ChaCha20-Poly1305), only in the local network.
"""
import base64, hashlib, json, os, re, secrets, socket, ssl, struct, sys, tempfile, threading, time, urllib.parse, zlib
from pathlib import Path

PORT, BAKE = 47370, 47371
FOLDER = Path(os.environ.get("XDG_CONFIG_HOME") or Path.home() / ".config") / "nx2phone"
LIVE = Path(__file__).resolve().parents[2] / "logs"
BUTTONS = {n: 1 << i for i, n in enumerate("A B X Y LS RS L R ZL ZR PLUS MINUS LEFT UP RIGHT DOWN".split())}
KEYS = {"HOME": 172, "BACK": 158, "RECENT": 580, "APPS": 204, "ENTER": 28, "ESC": 1, "UP": 103, "DOWN": 108, "LEFT": 105,
          "RIGHT": 106, "POWER": 116, "VOLUP": 115, "VOLDOWN": 114, "MUTE": 113, "MENU": 139, "NOTIFICATIONS": 444}


class Failure(RuntimeError):
    pass


def secret(create=False):
    f = FOLDER / "key"
    if not f.exists() and create:
        FOLDER.mkdir(mode=0o700, parents=True, exist_ok=True)
        with os.fdopen(os.open(f, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600), "wb") as dest:
            dest.write(secrets.token_bytes(32))
    if not f.exists():
        raise Failure(f"no key in {f}: nx2phone.py makekey")
    return f


def search(seconds=6.0):
    """The console's address: given, used last, or from its beacon."""
    if os.environ.get("NX2PHONE_IP"):
        return os.environ["NX2PHONE_IP"]
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind(("", BAKE))
    s.settimeout(0.5)
    stop = time.monotonic() + seconds
    try:
        while time.monotonic() < stop:
            try:
                text, (ip, _) = s.recvfrom(300)
            except socket.timeout:
                continue
            if text.startswith(b"NX2PHONE-DEV "):
                FOLDER.mkdir(mode=0o700, parents=True, exist_ok=True)
                (FOLDER / "last").write_text(ip + "\n")
                return ip
    finally:
        s.close()
    if (FOLDER / "last").exists():   # a router that does not pass on beacons
        return (FOLDER / "last").read_text().strip()
    raise Failure("no console found: does NX2Phone Dev run, and is it in the same Wi-Fi?")


class Console:
    """One connection, one command after the other."""

    def __init__(self, ip=None, patience=60.0):
        self.ip = ip or search()
        psk = secret().read_bytes()
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
        ctx.check_hostname, ctx.verify_mode = False, ssl.CERT_NONE   # both know the key, that is their identification
        ctx.minimum_version = ctx.maximum_version = ssl.TLSVersion.TLSv1_2
        ctx.set_ciphers("ECDHE-PSK-CHACHA20-POLY1305")
        ctx.set_psk_client_callback(lambda _: ("nx2phone", psk))
        try:
            raw = socket.create_connection((self.ip, PORT), timeout=5)
            raw.settimeout(patience)
            self.s = ctx.wrap_socket(raw)
        except (OSError, ssl.SSLError) as e:
            raise Failure(f"no connection to {self.ip}:{PORT} ({e})") from e
        self.rest = b""

    def _read_blocks(self, n):
        parts = []
        while n:
            if not self.rest:
                self.rest = self.s.recv(65536)
                if not self.rest:
                    raise Failure("the console hung up")
            part, self.rest = self.rest[:n], self.rest[n:]
            parts.append(part)
            n -= len(part)
        return b"".join(parts)

    def ask(self, *words, data=None, patience=None):
        line = " ".join([words[0]] + [urllib.parse.quote(str(w), safe="/._-") for w in words[1:]]) + "\n"
        before = self.s.gettimeout()
        if patience:
            self.s.settimeout(patience)
        try:
            self.s.sendall(line.encode())
            if data is not None:
                self.s.sendall(data)
            head = b""
            while not head.endswith(b"\n"):
                head += self._read_blocks(1)
            if head.startswith(b"ERR "):
                raise Failure(head[4:].decode(errors="replace").strip())
            return self._read_blocks(int(head.split()[1]))
        except (OSError, ssl.SSLError) as e:
            raise Failure(f"the connection broke off ({e})") from e
        finally:
            if patience:
                try:
                    self.s.settimeout(before)
                except OSError:
                    pass

    def close(self):
        try:
            self.s.sendall(b"BYE\n")
        except OSError:
            pass
        self.s.close()

    # ---- what can be done with it ----
    def status(self):
        return dict(z.split("=", 1) for z in self.ask("INFO").decode().splitlines() if "=" in z)

    def log(self, offs=0, ms=0):
        """(begin, end, text) from a position on; waits up to ms for something new."""
        head, text = self.ask("LOG", offs, ms).split(b"\n", 1)
        a, e = map(int, head.split())
        return a, e, text

    def picture(self, divider=1):
        raw = self.ask("SHOT", divider)
        head, px = raw.split(b"\n", 1)
        _, b, h = head.split()
        return png(int(b), int(h), px)

    def sh(self, command, seconds=20):
        text = self.ask("SH", seconds, command, patience=seconds + 30).decode(errors="replace")
        m = re.search(r"\n\[status (\d+)([^\]]*)\]\n$", text)
        return (text[:m.start()], int(m[1]), m[2].strip(", ")) if m else (text, -1, "")

    def send(self, source, dest):
        b = Path(source).read_bytes()
        self.ask("PUT", dest, len(b), hashlib.sha256(b).hexdigest(), data=b, patience=max(60, len(b) / 200000))
        return len(b)

    def install(self, apk):
        dest = f"/data/local/tmp/{secrets.token_hex(4)}.apk"
        self.send(apk, dest)
        text, st, _ = self.sh(f"chmod 644 {dest}; pm install -r -g {dest}; r=$?; rm {dest}; exit $r", 300)
        return text.strip(), st

    def fresh(self, nro, patience=90):
        """New version: upload, check, replace, restart, wait for it."""
        b = Path(nro).read_bytes()
        ident = re.search(rb"0\.\d+\.\d+\+[0-9a-f]{8}(?:-dirty)?", b)
        if b[0x10:0x14] != b"NRO0" or not ident:
            raise Failure("this is not NX2Phone")
        the_run = self.status()["run"]
        self.send(nro, "app/NX2Phone-Dev.nro")
        self.ask("RESTART")
        self.close()
        stop = time.monotonic() + patience
        while time.monotonic() < stop:
            time.sleep(1)
            try:
                k = Console(self.ip, 10)
                st = k.status()
                k.close()
            except Failure:
                continue
            if st["run"] != the_run:
                if st["build"] != ident[0].decode():
                    raise Failure(f"{st['build']} runs instead of {ident[0].decode()}")
                return st
        raise Failure(f"NX2Phone is not back after {patience} seconds")

    def release(self, nro):
        """Replace the program of the release version. It lies beside the Dev version and does not run just now."""
        b = Path(nro).read_bytes()
        ident = re.search(rb"0\.\d+\.\d+\+[0-9a-f]{8}(?:-dirty)?", b)
        if b[0x10:0x14] != b"NRO0" or not ident or b"bridge/key" in b:
            raise Failure("this is not the release version")
        old = self.ask("GET", "release/manifest.sha256", patience=60).decode().splitlines()
        self.send(nro, "release/NX2Phone.nro")             # checked, and renamed only after that (bridge.c)
        line = f"{hashlib.sha256(b).hexdigest()}  {len(b)}  NX2Phone.nro"
        listing = "\n".join(line if z.endswith("  NX2Phone.nro") else z for z in old) + "\n"
        m = listing.encode()
        self.ask("PUT", "release/manifest.sha256", len(m), hashlib.sha256(m).hexdigest(), data=m)
        return ident[0].decode()

    def update(self, package, say=print):
        """A whole package without a cable: both programs and what has changed on the phone's disk. The Dev version puts it
        into both when it restarts (stage/update.c). Broken off and repeated, it goes on where it was."""
        sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "release"))
        import update
        package = Path(package).resolve()
        fresh = {v: package / "SD/switch" / v for v in ("NX2Phone-Dev", "NX2Phone")}
        there = {v: self.ask("GET", f"{o}/manifest.sha256", patience=60).decode().splitlines() for v, o in
                (("NX2Phone-Dev", "app"), ("NX2Phone", "release"))}
        disk = lambda lines: [z for z in lines if "  disk/root." in z]       # noqa: E731
        expected = (fresh["NX2Phone-Dev"] / "manifest.sha256").read_text().splitlines()
        outdated = [v for v in fresh if disk(there[v]) != disk(expected)]
        if outdated:
            old = [p for p in package.parent.glob("*/SD/switch/NX2Phone-Dev") if (p / "manifest.sha256").exists() and
                   disk((p / "manifest.sha256").read_text().splitlines()) == disk(there[outdated[0]])]
            if not old:
                raise Failure("the package that is on the card is not on the PC any more: please use install_usb.py")
            fits = [v for v in outdated if disk(there[v]) == disk(there[outdated[0]])]
            with tempfile.TemporaryDirectory(dir=package.parent) as folder:
                folder = Path(folder) / "update"
                chunks, total_bytes = update.build(old[0] / "disk", fresh["NX2Phone-Dev"] / "disk", folder,
                                              {v: fresh[v] / "manifest.sha256" for v in fits})
                say(f"Disk for {' and '.join(fits)}: {chunks >> 2} MiB are new, {total_bytes >> 20} MiB go over")
                self._send_over(folder, total_bytes, say)
        say(f"Release version: {self.release(fresh['NX2Phone'] / 'NX2Phone.nro')}")
        return self.fresh(fresh["NX2Phone-Dev"] / "NX2Phone-Dev.nro", 600 if outdated else 90)

    def _send_over(self, folder, total_bytes, say):
        ident = (folder / "id").read_bytes()
        try:
            goes_on = self.ask("GET", "app/update/id") == ident
            da = {z.split(" ", 2)[2]: int(z.split(" ", 2)[1]) for z in self.ask("LS", "app/update").decode().splitlines()} if goes_on else {}
        except Failure:
            da = {}
        self.send(folder / "id", "app/update/id")
        begun, done, sent = time.monotonic(), 0, 0
        for p in sorted((p for p in folder.iterdir() if p.name != "id"), key=lambda p: (p.name == "ready", p.name)):
            n = p.stat().st_size
            if da.get(p.name) != n or p.name == "ready":
                self.send(p, f"app/update/{p.name}")
                sent += n
            done += n
            if p.name.startswith("root-"):
                say(f"  {done >> 20} of {total_bytes >> 20} MiB, {sent / 1048576 / (time.monotonic() - begun):.1f} MiB/s")

    def verify(self, say=print):
        """Compare each file of both versions on the card with its list. The data is in no list."""
        wrong = 0
        for v, o in (("NX2Phone-Dev", "app"), ("NX2Phone", "release")):
            for line in self.ask("GET", f"{o}/manifest.sha256", patience=60).decode().splitlines():
                total, _, name = line.split("  ", 2)
                if name.startswith("disk/data."):
                    continue
                try:
                    good = self.ask("SUM", f"{o}/{name}", patience=300).decode() == total
                except Failure as e:
                    good, name = False, f"{name} ({e})"
                wrong += not good
                say(f"{v}/{name}: {'the same' if good else 'DIFFERENT'}")
        return wrong


def png(b, h, rgba):
    def chunk(which, d):
        return struct.pack(">I", len(d)) + which + d + struct.pack(">I", zlib.crc32(which + d))
    lines = b"".join(b"\0" + rgba[y * b * 4:(y + 1) * b * 4] for y in range(h))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", b, h, 8, 6, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(lines, 6))
            + chunk(b"IEND", b""))


class Follow(threading.Thread):
    """Follows the console's log, also over restarts, and saves each run as a file."""

    def __init__(self, print_out=None, ip=None):
        super().__init__(daemon=True)
        self.print_out, self.ip, self.lines, self.running, self.reason, self.the_run = print_out, ip, [], True, "no connection yet", ""
        self.fresh = threading.Condition()

    def run(self):
        while self.running:
            try:
                k = Console(self.ip, 40)
                st = k.status()
                self.the_run, self.reason = st["run"], ""
                LIVE.mkdir(parents=True, exist_ok=True)
                spot, rest = 0, b""
                with open(LIVE / f"live-{int(st['run']):04d}-{st['build'].split('+')[1]}.log", "wb") as f:
                    while self.running:
                        offs, _, text = k.log(spot, 2000)
                        if text and spot and offs > spot:
                            f.write(f"[... {offs - spot} bytes missed ...]\n".encode())
                        if not text:
                            continue
                        spot = offs + len(text)
                        f.write(text)
                        f.flush()
                        *whole, rest = (rest + text).split(b"\n")
                        whole = [z.decode(errors="replace") for z in whole]
                        with self.fresh:
                            self.lines.extend(whole)
                            del self.lines[:-200000]
                            self.fresh.notify_all()
                        if self.print_out:
                            self.print_out(whole)
            except Failure as e:
                self.reason = str(e)
            time.sleep(1)

    def hits(self, pattern, counts):
        m = re.compile(pattern) if pattern else None
        with self.fresh:
            return [z for z in self.lines if not m or m.search(z)][-counts:]

    def wait_for(self, pattern, seconds):
        """Waits for a line that is not there yet."""
        m, stop = re.compile(pattern), time.monotonic() + seconds
        with self.fresh:
            n = len(self.lines)
            while time.monotonic() < stop:
                for z in self.lines[n:]:
                    if m.search(z):
                        return z
                n = len(self.lines)
                self.fresh.wait(max(0.0, min(1.0, stop - time.monotonic())))
        return None


# ---- as an MCP server ----
def tool(name, text, **fields):
    required = [n for n, (_, _, p) in fields.items() if p]
    return {"name": name, "description": text, "inputSchema": {"type": "object", "required": required, "properties": {
        n: {"type": which, "description": d} for n, (which, d, _) in fields.items()}}}


TOOLS = [
    tool("status", "Version, run, memory, threads and pictures of NX2Phone Dev on the Switch 2."),
    tool("logs", "Live log of the console: the last lines, only matching ones if wanted.", pattern=("string", "regular expression", False),
             lines=("integer", "at most so many, default 100", False)),
    tool("wait_for_log", "Waits until a new line of the log matches the pattern.", pattern=("string", "regular expression", True),
             seconds=("integer", "at most, default 30", False)),
    tool("picture", "Screenshot of the console (1280x720).", divider=("integer", "1 full size, 2 half (default), 4 a quarter", False)),
    tool("tap", "Taps the screen, or swipes if x2 and y2 are given.", x=("integer", "0 to 1279", True), y=("integer", "0 to 719", True),
             x2=("integer", "end of the swipe", False), y2=("integer", "end of the swipe", False), ms=("integer", "duration", False)),
    tool("button", "Presses buttons of the controller: " + " ".join(BUTTONS) + ", several with +.", button=("string", "e.g. A or MINUS+Y", True), ms=("integer", "duration", False)),
    tool("press", "Presses a key of the phone: " + " ".join(KEYS) + " or a Linux number.", key=("string", "z. B. HOME", True)),
    tool("turn", "Acts as if the console was held differently: 0 landscape, 1 left side down, 2 upside down, 3 right side down, -1 as it really lies.",
             position=("integer", "-1 to 3", True)),
    tool("shell", "Runs a command in the phone as root (Android shell: am, pm, dumpsys, logcat, ps ...).", command=("string", "", True),
             seconds=("integer", "at most, default 20", False)),
    tool("memory", "Who takes the memory: a report for each process."),
    tool("cores", "Who takes the CPU cores, measured over ms.", ms=("integer", "default 1000", False)),
    tool("install_app", "Installs an APK file from the PC right now.", file=("string", "path on the PC", True)),
    tool("install_version", "Installs a new NX2Phone-Dev.nro, restarts and checks that it runs.", file=("string", "path of the NRO on the PC", True)),
    tool("restart", "Ends NX2Phone Dev in order and starts it again."),
    tool("get_file", "Copies a file to the PC (app/..., diag/... on the card, /... in the phone).", source=("string", "", True), target=("string", "path on the PC", True)),
    tool("put_file", "Copies a file from the PC to the card (app/..., diag/...) or into the phone (/...).", source=("string", "path on the PC", True), target=("string", "", True)),
]


def run_all(name, a, follower):
    """The result of an MCP tool as a list of contents."""
    def text(t):
        return [{"type": "text", "text": t if t.strip() else "(nothing)"}]
    if name == "logs":
        z = follower.hits(a.get("pattern"), int(a.get("lines") or 100))
        return text("\n".join(z) if z else f"no lines ({follower.reason or 'nothing matches'})")
    if name == "wait_for_log":
        return text(follower.wait_for(a["pattern"], int(a.get("seconds") or 30)) or "no matching line in this time")
    k = Console()
    try:
        if name == "status":
            return text("\n".join(f"{n}={w}" for n, w in k.status().items()))
        if name == "picture":
            return [{"type": "image", "mimeType": "image/png", "data": base64.b64encode(k.picture(int(a.get("divider") or 2))).decode()}]
        if name == "tap":
            x, y = int(a["x"]), int(a["y"])
            k.ask("TOUCH", x, y, int(a.get("x2", x)), int(a.get("y2", y)), int(a.get("ms") or (300 if "x2" in a else 60)))
        elif name == "button":
            k.ask("PAD", button(a["button"]), int(a.get("ms") or 100))
        elif name == "press":
            k.ask("KEY", press_key(a["key"]))
        elif name == "turn":
            k.ask("SIDE", int(a["position"]))
        elif name == "shell":
            t, st, how = k.sh(a["command"], int(a.get("seconds") or 20))
            return text(f"{t.rstrip()}\n[status {st}{', ' + how if how else ''}]")
        elif name == "memory":
            return text(memory(k))
        elif name == "cores":
            return text(k.ask("TOP", int(a.get("ms") or 1000)).decode())
        elif name == "install_app":
            t, st = k.install(a["file"])
            return text(f"{t}\n[Status {st}]")
        elif name == "install_version":
            st = k.fresh(a["file"])
            return text(f"runs: {st['build']}, run {st['run']}")
        elif name == "restart":
            k.ask("RESTART")
        elif name == "get_file":
            Path(a["target"]).write_bytes(k.ask("GET", a["source"], patience=600))
        elif name == "put_file":
            k.send(a["source"], a["target"])
        else:
            raise Failure("there is no such tool")
        return text("done")
    finally:
        k.close()


def mcp():
    follower = Follow()
    follower.start()
    for line in sys.stdin:
        try:
            f = json.loads(line)
        except ValueError:
            continue
        which, nr = f.get("method"), f.get("id")
        if nr is None:
            continue
        answer = {"jsonrpc": "2.0", "id": nr}
        if which == "initialize":
            answer["result"] = {"protocolVersion": f["params"].get("protocolVersion", "2025-06-18"), "capabilities": {"tools": {}},
                                 "serverInfo": {"name": "nx2phone", "version": "1.0"},
                                 "instructions": "NX2Phone Dev runs on the user's Nintendo Switch 2. Call status first; logs reads live."}
        elif which == "tools/list":
            answer["result"] = {"tools": TOOLS}
        elif which == "tools/call":
            try:
                answer["result"] = {"content": run_all(f["params"]["name"], f["params"].get("arguments") or {}, follower)}
            except (Failure, OSError, KeyError, ValueError, re.error) as e:
                answer["result"] = {"content": [{"type": "text", "text": f"Error: {e}"}], "isError": True}
        elif which == "ping":
            answer["result"] = {}
        else:
            answer["error"] = {"code": -32601, "message": "unknown"}
        print(json.dumps(answer, ensure_ascii=False), flush=True)
    return 0


# ---- by hand ----
def button(names):
    try:
        return sum(BUTTONS[n] for n in names.upper().split("+"))
    except KeyError as e:
        raise Failure(f"There is no button {e}: {' '.join(BUTTONS)}") from e


def press_key(name):
    if name.upper() not in KEYS and not name.isdigit():
        raise Failure(f"There is no key {name}: {' '.join(KEYS)}")
    return KEYS.get(name.upper()) or int(name)


def memory(k):
    """Asks for the report and reads it from the log."""
    _, stop, _ = k.log(1 << 62)
    k.ask("MEM")
    return "\n".join(re.sub(r"^\[ *([\d.]+)\] #\d+ \S+ +\S+ +", "", z) for z in k.log(stop, 1000)[2].decode(errors="replace").splitlines()
                     if "asked by the PC" in z or "HOST.MEM" in z)


def main(a):
    if not a or a[0] in ("-h", "--help", "help"):
        print(__doc__)
        return 0
    what, a = a[0], a[1:]
    if what == "makekey":
        print(secret(create=True))
        return 0
    if what == "mcp":
        return mcp()
    if what == "log" and "-f" in a:
        m = re.compile(a[a.index("-g") + 1]) if "-g" in a else None
        Follow(lambda zz: [print(z, flush=True) for z in zz if not m or m.search(z)]).run()
        return 0
    k = Console()
    if what == "status":
        for n, w in k.status().items():
            print(f"{n:18} {w}")
    elif what == "log":
        m, spot = re.compile(a[a.index("-g") + 1]) if "-g" in a else None, 0
        while True:
            offs, stop, text = k.log(spot)
            for z in text.decode(errors="replace").splitlines():
                if not m or m.search(z):
                    print(z)
            spot = offs + len(text)
            if not text or spot >= stop:
                break
    elif what == "wait":
        m, stop, spot = re.compile(a[0]), time.monotonic() + float(a[1] if len(a) > 1 else 60), 0
        while time.monotonic() < stop:
            offs, _, text = k.log(spot, 1000)
            for z in text.decode(errors="replace").splitlines():
                if m.search(z):
                    print(z)
                    k.close()
                    return 0
            spot = offs + len(text)
        print("no matching line in this time", file=sys.stderr)
        return 1
    elif what == "picture":
        Path(a[0]).write_bytes(k.picture(int(a[1]) if len(a) > 1 else 1))
    elif what == "tap":
        k.ask("TOUCH", a[0], a[1], a[0], a[1], a[2] if len(a) > 2 else 60)
    elif what == "swipe":
        k.ask("TOUCH", *a[:4], a[4] if len(a) > 4 else 300)
    elif what == "button":
        k.ask("PAD", button(a[0]), a[1] if len(a) > 1 else 100)
    elif what == "press":
        k.ask("KEY", press_key(a[0]))
    elif what == "turn":
        k.ask("SIDE", a[0])
    elif what == "input":
        k.ask("INPUT", a[0])
    elif what == "sh":
        secs = int(a[1]) if a[0] == "-t" else 20
        text, st, how = k.sh(" ".join(a[2:] if a[0] == "-t" else a), secs)
        print(text, end="" if text.endswith("\n") else "\n")
        if how:
            print(how, file=sys.stderr)
        return st
    elif what == "memory":
        print(memory(k))
    elif what == "cores":
        print(k.ask("TOP", a[0] if a else 1000).decode(), end="")
    elif what == "threads":
        k.ask("DUMP")
    elif what == "record":
        k.ask("TRACE", {"on": 1, "off": 0}[a[0]])
    elif what == "programs":
        print(k.ask("PROCS").decode(errors="replace"), end="")
    elif what == "maps":
        print(k.ask("MAPS", a[0]).decode(errors="replace"), end="")
    elif what == "ls":
        print(k.ask("LS", a[0]).decode(), end="")
    elif what == "get":
        Path(a[1]).write_bytes(k.ask("GET", a[0], patience=600))
    elif what == "put":
        print(k.send(a[0], a[1]), "Bytes")
    elif what == "install":
        text, st = k.install(a[0])
        print(text)
        return st
    elif what == "new":
        st = k.fresh(a[0])
        print(f"runs: {st['build']}, run {st['run']}")
        return 0
    elif what == "release":
        print(f"Release version on the card: {k.release(a[0])}")
    elif what == "update":
        st = k.update(a[0])
        print(f"runs: {st['build']}, run {st['run']}")
        return 0
    elif what == "verify":
        return 1 if k.verify() else 0
    elif what in ("restart", "quit"):
        k.ask("RESTART" if what == "restart" else "QUIT")
    else:
        print(__doc__)
        return 2
    k.close()
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main(sys.argv[1:]))
    except Failure as e:
        sys.exit(f"nx2phone: {e}")
    except (KeyboardInterrupt, BrokenPipeError):
        sys.exit(130)
