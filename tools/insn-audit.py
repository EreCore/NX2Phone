#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""AArch64 instruction audit of guest ELF objects for the Switch 2.

On the console every instruction that traps at EL0 ends the whole game's
process (rt/elf/rewrite.h), while QEMU and Linux turn the same trap into a
SIGILL for one guest program - or execute an instruction the real
Cortex-A78C does not have. This tool disassembles the executable sections
(SHF_EXECINSTR, as the loader scans them) twice with llvm-objdump, once with
every extension and once with --mcpu=cortex-a78c, and reports per file:

  udf          UDF #imm (0x0000xxxx). rewrite.c leaves it alone, like any
               other word outside 0xd4..0xd6: a linear sweep cannot tell a
               zero/small data word from an executed UDF. "after_noreturn"
               counts the ones that follow an unconditional branch/return
               (the shape of a compiler-made trap after a noreturn call).
  daif         MSR DAIFSet/DAIFClr (EL0 traps unless SCTLR_EL1.UMA)
  msr_imm_el1  other MSR (immediate) forms that are UNDEFINED at EL0
               (SPSel, PAN, UAO, ALLINT, SME SVCR, MTE TCO on an A78C)
  pac_hint     PACIASP/AUTIASP & co. (HINT space: NOP without PAuth, real
               signing with it; the A78C has PAuth)
  bti          BTI (HINT space)
  pac_insn     PAuth outside the HINT space (RETAA, BLRAA, LDRAA, PACIA ...)
  rndr         MRS RNDR/RNDRRS (no FEAT_RNG on the A78C; rewrite.c: trap veneer)
  gap          decodes with all extensions but not on a Cortex-A78C, by
               mnemonic (SVE/SME/i8mm/bf16/LSE128 ... - executed, these trap)

A word in "gap" is executed only if the program takes that path: libraries
choose such code after asking getauxval(AT_HWCAP) or the emulated ID
registers, which NX2Linux reports without SVE, i8mm, BF16, RNG, PAC or BTI.
The symbol names tell whether a hit is such a dispatched routine.

Usage: insn-audit.py [--json OUT] [--samples N] FILE...
"""
import argparse
import collections
import json
import re
import subprocess
import sys

LINE = re.compile(r"^\s*([0-9a-f]+):\s+([0-9a-f]{8})\s+(.*)$")
LABEL = re.compile(r"^[0-9a-f]+ <(.+)>:$")

PAC_HINT = {0xd503233f: "paciasp", 0xd503237f: "pacibsp", 0xd50323bf: "autiasp", 0xd50323ff: "autibsp",
            0xd503231f: "paciaz", 0xd503235f: "pacibz", 0xd503239f: "autiaz", 0xd50323df: "autibz",
            0xd503211f: "pacia1716", 0xd503215f: "pacib1716", 0xd503219f: "autia1716",
            0xd50321df: "autib1716", 0xd50320ff: "xpaclri"}
BTI = {0xd503241f, 0xd503245f, 0xd503249f, 0xd50324df}
PAC_MNEM = re.compile(r"^(retaa|retab|braaz?|brabz?|blraaz?|blrabz?|eretaa|eretab|ldraa|ldrab|"
                      r"pac(i|d)(a|b|za|zb)|aut(i|d)(a|b|za|zb)|xpac(i|d)|pacga)$")
# unconditional control transfer: what precedes a compiler-made trap
NORETURN_BEFORE = re.compile(r"^(bl|b|br|blr|ret|braa\w*|blraa\w*|retaa|retab)$")


def classify_raw(w):
    if (w & 0xffff0000) == 0:
        return "udf"
    if (w & 0xfffff0df) == 0xd50340df:
        return "daif"
    if (w & 0xfff8f01f) == 0xd500401f:   # MSR (immediate): op1 bits 18..16, CRm, op2
        op1, op2 = (w >> 16) & 7, (w >> 5) & 7
        if (op1 == 0 and op2 in (3, 4, 5)) or op1 == 1 or (op1 == 3 and op2 in (3, 4)):
            return "msr_imm_el1"
    if w in PAC_HINT:
        return "pac_hint"
    if w in BTI:
        return "bti"
    if (w & 0xffffffc0) == 0xd53b2400:   # MRS Xt, RNDR / RNDRRS (op2 bit 5, Rt bits 4..0)
        return "rndr"
    return None


def objdump(path, mcpu):
    cmd = ["llvm-objdump", "-d", "--no-print-imm-hex", path]
    if mcpu:
        cmd.insert(2, "--mcpu=" + mcpu)
    return subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True, bufsize=1 << 20)


def audit(path, samples):
    full, a78 = objdump(path, None), objdump(path, "cortex-a78c")
    counts = collections.Counter()
    gap = collections.Counter()
    gap_syms = collections.defaultdict(collections.Counter)
    where = collections.defaultdict(list)
    sym = "?"
    prev_mn = ""
    words = 0
    for lf, la in zip(full.stdout, a78.stdout):
        m = LABEL.match(lf.strip())
        if m:
            sym = m.group(1)
            continue
        m = LINE.match(lf)
        if not m:
            continue
        words += 1
        w = int(m.group(2), 16)
        text = m.group(3).strip()
        mn = text.split(None, 1)[0] if text else ""
        k = classify_raw(w)
        if k:
            counts[k] += 1
            if k == "udf" and NORETURN_BEFORE.match(prev_mn):
                counts["udf_after_noreturn"] += 1
                if len(where["udf_after_noreturn"]) < samples:
                    where["udf_after_noreturn"].append("%s %s" % (m.group(1), sym))
            elif len(where[k]) < samples:
                where[k].append("%s %s" % (m.group(1), sym))
        if PAC_MNEM.match(mn):
            counts["pac_insn"] += 1
            if len(where["pac_insn"]) < samples:
                where["pac_insn"].append("%s %s %s" % (m.group(1), mn, sym))
        ma = LINE.match(la)
        if ma and ma.group(1) == m.group(1) and "<unknown>" in ma.group(3) and "<unknown>" not in text \
                and k is None:
            gap[mn] += 1
            gap_syms[mn][sym.split("+")[0]] += 1
        prev_mn = mn
    full.wait()
    a78.wait()
    return {
        "file": path, "words": words, "counts": dict(counts),
        "gap": dict(gap.most_common()),
        "gap_symbols": {mn: dict(c.most_common(samples)) for mn, c in gap_syms.items()},
        "samples": dict(where),
    }


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--json")
    ap.add_argument("--samples", type=int, default=5)
    ap.add_argument("files", nargs="+")
    a = ap.parse_args()
    results = []
    for f in a.files:
        r = audit(f, a.samples)
        results.append(r)
        c = r["counts"]
        print("%s: %d words, udf %d (after noreturn %d), daif %d, msr_imm_el1 %d, pac_hint %d, bti %d, "
              "pac_insn %d, rndr %d, gap %d" % (
                  f, r["words"], c.get("udf", 0), c.get("udf_after_noreturn", 0), c.get("daif", 0),
                  c.get("msr_imm_el1", 0), c.get("pac_hint", 0), c.get("bti", 0), c.get("pac_insn", 0),
                  c.get("rndr", 0), sum(r["gap"].values())))
        for mn, n in list(r["gap"].items())[:12]:
            syms = ", ".join("%s:%d" % kv for kv in list(r["gap_symbols"][mn].items())[:3])
            print("    gap %-12s %7d  %s" % (mn, n, syms))
        for k, v in r["samples"].items():
            print("    %-18s %s" % (k, "; ".join(v[:3])))
        sys.stdout.flush()
    if a.json:
        with open(a.json, "w") as fp:
            json.dump(results, fp, indent=1)


if __name__ == "__main__":
    main()
