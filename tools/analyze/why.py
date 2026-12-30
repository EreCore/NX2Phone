#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Why did what end? Reads the log of a run and names, for each program that did not stop by itself, everything that
our runtime and the program itself complained about just before. Without search words: on 29 December 2026 the reason
for the ends of a game ("no address range of 32 GiB") was in the log for four runs, and the search went past it.
Project maintainer: EreCore (Dean Schroeder)

  why.py <folder or master.log> ... [-s seconds before it, default 12] [--short: one line for each run]
"""
import argparse
import collections
import pathlib
import re

LINE = re.compile(r"^\[ *([\d.]+)\] #(\d+) (\w) (\S+) +(\S+) +(\S+) *(.*)$")
START = re.compile(r"Start proc (\d+):([\w.:$-]+)/")
DEAD = re.compile(r"Process ([\w.:$-]+) \(pid (\d+)\) has died: (.*)")
SIGNAL = re.compile(r"Fatal signal (\d+ \(\w+\)).* in tid \d+ \(([^)]*)\), pid (\d+)")
# What Android complains about at every start, and what means nothing
NOISE = re.compile(r"avc:|perfetto_hprof|ProtoLog|sentinel fault|unknown path: /system_ext/framework/androidx|aconfig|Aconfig|partition_order|"
                   r"InputDispatcher|InputChannel|Slow operation|media\.metrics|DMABUFHEAPS|fs-verity|FileIntegrity|AccessPersistence|"
                   r"ResilientAtomicFile|RolesPersistence|SystemServiceRegistry: .*(ServiceNotFoundException|persistent_data_block|carrier_config)|GooglePlayServices|GoogleApiManager|TransitionChain|"
                   r"linkerconfig|GmsClient|Phenotype|FlagRegistrar|BillingClient|cr_media|EGL_SWAP_BEHAVIOR|101010-2|AppLovin|\tat |^ *at |"
                   r"crash_dump|debuggerd|OverlayConfig|LauncherProxyService|QUICKSTEP_SERVICE|AudioTrackShared|callBefore|setHasOverlayUi|"
                   r"Suspending all threads|AppWidget|usb$|Unknown dataspace|sent binder code|DynamiteModule|ConnectivityManager|BestClock")
OURS = ("HOST.", "RT.", "S5.MEMORY", "GFX", "KERNEL", "S5.APPS")
# Messages of ours that are a consequence and no reason: ended by a signal, frames of the stack, what is left over
SEQUENCE = re.compile(r"\[(7012|7013|7014|7015|8030|1633[48]|306[2-9]|3071|3091|3083|3107|3103|10000)\]")


def parse(where):
    file_name = where / "master.log" if where.is_dir() else where
    lines = []
    for z in open(file_name, errors="replace"):
        if m := LINE.match(z):
            lines.append((float(m[1]), m[5], m[6], m[7].rstrip(), z))
    return file_name, lines


IMPORTANT = re.compile(r"Fatal error|Out of memory|OutOfMemory|ENOMEM|FATAL EXCEPTION|EGL_BAD|Unable to (create|start)|[Cc]annot (map|allocate)|"
                     r"couldn't map|No such|abort\(|Abort message|IllegalState|NullPointer|No service published for|Manager wrapper not available")
# Who ended whom (rt/sys/dispatch.c). Some apps do it themselves and do not write down the fault before it
WHO = re.compile(r"\[7015\] pid \d+ \(Android (\d+)\) ends (itself|Android (\d+))")


def reason(lines, i, seconds, rest=5):
    """Complaints in the seconds before line i, equal ones put together, the latest last. All of ours and of those after
    which a program does not go on; of the others only the last ones."""
    stop, seen = lines[i][0], collections.OrderedDict()
    for t, part, which, text, _ in reversed(lines[max(0, i - 40000):i + 1]):
        if t < stop - seconds:
            break
        ours = part.startswith(OURS)
        if which not in ("WARN", "ERROR", "FATAL") and not (ours and "is ended" in text) and not IMPORTANT.search(text) or NOISE.search(text) or \
           ours and SEQUENCE.search(text):
            continue
        if ours and "is ended" in text and "no memory" not in text and "one more" not in text:
            continue        # cleared away, because an app is in front
        k = re.sub(r"0x[0-9a-f]+|\d+", "N", text)[:90]
        if k in seen:
            seen[k][0] += 1
        else:
            seen[k] = [1, t - stop, ("* " if ours else "! " if which == "FATAL" or IMPORTANT.search(text) else "  ") + text[:170]]
    remaining = [k for k, (_, _, x) in seen.items() if x[0] == " "][rest:]
    return [f"{d:8.2f} s {'%3dx' % n if n > 1 else '    '} {x}" for k, (n, d, x) in reversed(seen.items()) if k not in remaining]


def the_run(where, a):
    file_name, lines = parse(where)
    name, ends, ended, from_ = {}, [], set(), {}
    for i, (t, part, which, text, _) in enumerate(lines):
        if m := START.search(text):
            name[m[1]] = m[2]
        elif "Force stopping" in text or "Killing " in text:
            if m := re.search(r"Killing (\d+):", text):
                ended.add(m[1])
        elif m := WHO.search(text):
            from_[m[3] or m[1]] = ", ended itself" if not m[3] else f", ended by {name.get(m[1], 'Android ' + m[1])}"
        elif m := SIGNAL.search(text):
            ends.append((i, name.get(m[3], "pid " + m[3]), f"signal {m[1]} in thread {m[2]}", m[3]))
        elif "is ended: no memory" in text:
            ends.append((i, re.search(r"pid \d+", text)[0], "ended by us, no memory", ""))
        elif (m := DEAD.search(text)) and m[2] not in ended and not any(e[3] == m[2] for e in ends) and re.search(r"\b(fg|vis|TOP)\b", m[3]):
            ends.append((i, m[1], "gone, was in front" + from_.get(m[2], ""), m[2]))
    is_last = lines[-1][3] if lines else ""
    clean = "finished |" in is_last
    report = file_name.parent / "99_crash_dump.log"
    code = re.search(r"ErrorCode = (2168-\d+)", open(report, errors="replace").read()) if report.exists() else None
    which = "ended cleanly" if clean else f"THE GAME CRASHED {code[1]}" if code else "the log ends in the middle"
    head = f"{file_name.parent.name}: {lines[-1][0] if lines else 0:.0f} s, {which}, {len(ends)} programs ended unexpectedly"
    if a.short:
        reasons = collections.Counter()
        for i, *_ in ends + ([] if clean or not lines else [(len(lines) - 1,)]):
            for g in {re.sub(r"\d+", "N", x[18:])[:78] for x in reason(lines, i, a.s, 0)}:
                reasons[g.strip()] += 1
        print(head + "".join(f"\n      {n:3d}x {g}" for g, n in reasons.most_common(7)))
        return
    print("=" * 120 + "\n" + head)
    for i, who, how, _ in ends:
        print(f"\n{lines[i][0]:9.2f} s  {who}: {how}\n" + "\n".join(reason(lines, i, a.s)[-a.n:]))
    if not clean and lines:
        print("\nBefore the end of the whole game:\n" + "\n".join(reason(lines, len(lines) - 1, a.s)[-a.n:]))


p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
p.add_argument("run", type=pathlib.Path, nargs="+")
p.add_argument("-s", type=float, default=12)
p.add_argument("-n", type=int, default=24, help="at most so many lines for each end")
p.add_argument("--short", action="store_true")
o = p.parse_args()
for x in o.run:
    the_run(x, o)
