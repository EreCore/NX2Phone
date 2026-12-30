#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Makes an ART profile valid for a JAR in which we changed program code.
Project maintainer: EreCore (Dean Schroeder)

  bootprofile.py <profile> <old.jar> <new.jar> <new profile>

The profile has the checksum of each DEX file. If it does not match, dex2oat passes over everything that the profile says
about this file. Classes and methods are in it as numbers. They stay valid as long as the tables of the DEX file are the
same; otherwise this tool stops.
"""
import pathlib, struct, sys, zipfile

if len(sys.argv) != 5:
    sys.exit(__doc__)
profile, old, fresh, dest = map(pathlib.Path, sys.argv[1:])

def files(jar):
    with zipfile.ZipFile(jar) as z:
        return {i.filename: (i.CRC, z.read(i)) for i in z.infolist() if i.filename.endswith(".dex")}

def tables(d):
    """Strings, types, signatures, fields, methods and classes: number, place and contents (dex_file.h, struct Header)"""
    k = struct.unpack_from("<14I", d, 56)
    return k[:12] + (d[k[1]:k[11] + 32 * k[10]],)

a, n = files(old), files(fresh)
if a.keys() != n.keys():
    sys.exit("the JARs do not contain the same DEX files: %s, %s" % (sorted(a), sorted(n)))
swap = {}
for name, (crc, d) in a.items():
    if crc != n[name][0]:
        if tables(d) != tables(n[name][1]):
            sys.exit("more than program code has changed in %s" % name)
        swap[old.name + ("" if name == "classes.dex" else "!" + name)] = (crc, n[name][0])

b = bytearray(profile.read_bytes())
if b[:8] != b"pro\0" + b"016\0":
    sys.exit("%s: unknown version %r" % (profile, bytes(b[:8])))
which, place, length, unpacked = struct.unpack_from("<4I", b, 12)
if which or unpacked:
    sys.exit("%s: the list of DEX files is not at the beginning and unpacked" % profile)
o = place + 2
for _ in range(struct.unpack_from("<H", b, place)[0]):
    crc, _types, _methods, l = struct.unpack_from("<IIIH", b, o)
    name = bytes(b[o + 14:o + 14 + l]).decode()
    if name in swap:
        if crc != swap[name][0]:
            sys.exit("%s: the checksum of %s does not fit the old JAR" % (profile, name))
        struct.pack_into("<I", b, o, swap.pop(name)[1])
        print("%s: new checksum" % name)
    o += 14 + l
if o != place + length:
    sys.exit("%s: the list of DEX files is not built as expected" % profile)
if swap:
    sys.exit("%s does not know %s" % (profile, ", ".join(swap)))
dest.write_bytes(b)
