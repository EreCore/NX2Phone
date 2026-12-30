#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Single instructions in programs of the package that ask our machine for something impossible.
Project maintainer: EreCore (Dean Schroeder)

  adapt.py <package folder> <target folder that looks like the root of the device>

Each place is here with the checksum of the file, the old and the new instruction, and the reason. If any of that
does not match exactly, the tool stops.
"""
import hashlib
import os
import struct
import sys

SPOTS = [
    ("/apex/com.android.tethering/bin/netbpfload", "387a6501c13c2f46519d0a71dc99fb648b93d2a57eeff6a332a5dcf9395b0ce3", [
        # NetBpfLoad.cpp: "if (!jitLen && api_level_full >= NETBPFLOAD_25Q2_VER) return -ENOTSUP;"
        # Our kernel checks the network filters and runs them, but does not translate them into machine code.
        # cbnz w22, <good>  ->  b <good>
        (0xb6ec, 0x350008f6, 0x14000047),
        # "if (!loadObject(BPFROOT "dscpPolicy@funcs.o")) return false;" This filter marks packets by
        # urgency and calls itself, which the kernel only allows to translated ones. It is missing on the
        # disk (selection/core.txt).  bl loadObject  ->  mov w0, #1
        (0xd8d0, 0x940001d8, 0x52800020),
    ]),
    ("/apex/com.android.runtime/bin/linker64", "bdf85aa328cecc82f2714cba45ff22c934f1fdf9efbfabf9be4fbdbe712f8625", [
        # The loader shuffles the libraries of a program and moves each by a random amount. Without
        # chance, order and distances can be known before, and our runtime can map up to 16 libraries in
        # one piece (rt/mm/mm.c). The console's loader allows only 4096 pieces for everything.
        # __libc_arc4random_ready(): paciasp; sub sp, ...  ->  mov w0, #0; ret
        (0x71a20, 0xd503233f, 0x52800000), (0x71a24, 0xd100c3ff, 0xd65f03c0),
        # ReserveWithAlignmentPadding: if a library lies across a border of 2 MiB, a gap
        # of at least 2 MiB comes before it.  b.cs <gap>  ->  nop
        (0x5c3a8, 0x540008a2, 0xd503201f),
    ]),
]


def main():
    package, dest = sys.argv[1:3]
    for where, total, spots in SPOTS:
        with open(os.path.join(package, where.lstrip("/")), "rb") as f:
            d = bytearray(f.read())
        actual = hashlib.sha256(d).hexdigest()
        if actual != total:
            sys.exit(f"{where}: another version ({actual}), the places have to be looked for again")
        for o, old, fresh in spots:
            w, = struct.unpack_from("<I", d, o)
            if w != old:
                sys.exit(f"{where}: at {o:#x} there is {w:#010x} instead of {old:#010x}")
            struct.pack_into("<I", d, o, fresh)
        z = os.path.join(dest, where.lstrip("/"))
        os.makedirs(os.path.dirname(z), exist_ok=True)
        with open(z, "wb") as f:
            f.write(d)
        os.chmod(z, 0o755)
        print(f"{where}: {len(spots)} place(s) adapted")


main()
