#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Puts the names of the functions behind lines like "#03 /system/lib64/libc.so+0x81228".
Project maintainer: EreCore (Dean Schroeder)

  names.py <master.log> [package folder] [more folders that look like the root of the device]

The libraries of the package have the names of all functions, packed, in .gnu_debugdata.
"""
import bisect, lzma, os, re, struct, sys


def sections(d):
    shoff, = struct.unpack_from("<Q", d, 40)
    sz, n, si = struct.unpack_from("<HHH", d, 58)
    s = [struct.unpack_from("<IIQQQQIIQQ", d, shoff + i * sz) for i in range(n)] if shoff else []
    names = lambda x: d[s[si][4] + x[0]:d.index(b"\0", s[si][4] + x[0])].decode()
    return {names(x): x for x in s}, s


def functions(d, deeper=True):
    a, s = sections(d)
    r = []
    for name in (".symtab", ".dynsym"):
        if name in a:
            x = a[name]
            t = s[x[6]][4]
            for o in range(x[4], x[4] + x[5], 24):
                n, info, _, idx, val, size = struct.unpack_from("<IBBHQQ", d, o)
                if info & 15 == 2 and idx and val:
                    r.append((val, size, d[t + n:d.index(b"\0", t + n)].decode(errors="replace")))
    if deeper and ".gnu_debugdata" in a:
        x = a[".gnu_debugdata"]
        r += functions(lzma.decompress(d[x[4]:x[4] + x[5]]), False)
    return sorted(set(r))


def main():
    home = os.path.join(os.path.dirname(os.path.abspath(__file__)), "../external/package")
    places = sys.argv[2:] or [home]
    seen_libs = {}

    def name(lib, off):
        if lib not in seen_libs:
            seen_libs[lib] = []
            for o in places:
                p = os.path.join(o, lib.lstrip("/"))
                if os.path.isfile(p):
                    seen_libs[lib] = functions(open(p, "rb").read())
                    break
        f = seen_libs[lib]
        i = bisect.bisect_right(f, (off, 1 << 62, "")) - 1
        if i < 0 or not f:
            return ""
        v, n, s = f[i]
        return f"  {s}+{off - v:#x}" if off < v + max(n, 4096) else ""

    for z in open(sys.argv[1], errors="replace"):
        m = re.search(r"(#\d+ )(/\S+)\+(0x[0-9a-f]+)", z)
        if m:
            print(z.rstrip()[:14], m[1] + os.path.basename(m[2]) + "+" + m[3] + name(m[2], int(m[3], 16)))
        elif "is ended by signal" in z:
            print(z.rstrip())


main()
