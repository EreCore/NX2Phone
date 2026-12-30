#!/usr/bin/env python3
"""Refuse an NRO whose code contains a SVC the host game's process may not call.

Homebrew under kaiHEN runs in the host game's process. kaiHEN starts it with
its loader as the program (kaihen/bin/game/exefs.nsp) and with the game's own
rights. A SVC outside them ends the whole process at once, without a return
value and before any log line can be written: every NX2Linux 0.2.1 start died
that way in stage 4 (svcGetResourceLimitLimitValue, 0x30). hbloader's syscall
hints mark nearly every SVC as available, so the program cannot find this out
at run time.

Until 2026-12-19 this list came from the wrong file, kaihen/bin/hen/exefs.nsp:
those are the rights of kaiHEN's own service process (program 040000000000003a).
Read from the card's backup with kaiHEN 20261208.1:
  game process (Mario Kart World)   01-29 2c-2d 32-36 80
  kaiHEN's service process          01-29 34-35 40-45 51-52
So 40-45 (sessions, svcCreateEvent) and 51-52 passed the check although they
end the game. 2c-2d, 32, 33 and 36 are allowed under Mario Kart World, but no
other game's rights have been read: they stay refused here.

Every executable section is scanned for the AArch64 SVC encoding
(0xD4000001 | imm16 << 5); the enclosing symbol is reported.

Usage: check-svc.py [--allow=2c,2d,...] <elf> [...]   exit 0 = all OK
--allow is for NX2Phone-S0X only: it tries such calls on purpose.
"""
import struct
import sys

from elftools.elf.constants import SH_FLAGS
from elftools.elf.elffile import ELFFile

ALLOWED = set(range(0x01, 0x2A)) | {0x34, 0x35, 0x80}

# In the binary, but never reached: {SVC: (function, SVC it depends on)}.
# libnx's tmemClose() unmaps transfer memory only if tmemMap() has mapped it,
# and svcMapTransferMemory (0x51) is not linked. With it, this fails again.
UNREACHABLE = {0x52: ('svcUnmapTransferMemory', 0x51)}


def functions(elf):
    out = []
    symtab = elf.get_section_by_name('.symtab')
    if symtab is None:
        return out
    for sym in symtab.iter_symbols():
        if sym['st_info']['type'] in ('STT_FUNC', 'STT_NOTYPE') and sym['st_value'] and sym.name and not sym.name.startswith('$'):
            out.append((sym['st_value'], sym['st_value'] + sym['st_size'], sym.name))
    out.sort()
    return out


def owner(funcs, addr):
    """The function containing addr, else the nearest symbol below it
    (libounce's assembler SVC wrappers carry no size)."""
    best = None
    for lo, hi, name in funcs:
        if lo <= addr < hi:
            return name
        if lo <= addr and (best is None or lo > best[0]):
            best = (lo, name)
    return best[1] if best else '?'


def check(path):
    bad = []
    present = set()
    with open(path, 'rb') as f:
        elf = ELFFile(f)
        funcs = functions(elf)
        for sec in elf.iter_sections():
            if not sec['sh_flags'] & SH_FLAGS.SHF_EXECINSTR:
                continue
            data = sec.data()
            base = sec['sh_addr']
            for off in range(0, len(data) - 3, 4):
                w = struct.unpack_from('<I', data, off)[0]
                if w & 0xFFE0001F != 0xD4000001:
                    continue
                imm = (w >> 5) & 0xFFFF
                present.add(imm)
                if imm not in ALLOWED:
                    bad.append((imm, base + off, owner(funcs, base + off)))
    bad = [b for b in bad if b[0] not in UNREACHABLE or b[2] != UNREACHABLE[b[0]][0] or UNREACHABLE[b[0]][1] in present]
    for imm, addr, name in bad:
        print("%s: SVC 0x%02x at %#x in %s is not permitted in the host game's process" % (path, imm, addr, name))
    return not bad


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    files = []
    for a in sys.argv[1:]:
        if a.startswith('--allow='):
            extra = {int(x, 16) for x in a[8:].split(',')}
            ALLOWED.update(extra)
            print('check-svc: also allowed here: ' + ' '.join('%02x' % x for x in sorted(extra)))
        else:
            files.append(a)
    ok = all([check(p) for p in files])
    if ok:
        print('check-svc: %d file(s) OK' % len(files))
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
