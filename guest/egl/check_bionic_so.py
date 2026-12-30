#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Verify ELF structure, 16-KiB alignment, hashing and bionic libc.map.txt symbol cleanliness.
# Project maintainer: EreCore (Dean Schroeder)
import argparse
import os
import re
import struct
import sys

from elftools.elf.constants import P_FLAGS, SH_FLAGS
from elftools.elf.elffile import ELFFile

REQUIRED_EXPORTS = {
    "libEGL_nx2.so": [
        "eglGetDisplay", "eglGetPlatformDisplay", "eglInitialize", "eglTerminate",
        "eglGetError", "eglQueryString", "eglGetConfigs", "eglChooseConfig",
        "eglGetConfigAttrib", "eglBindAPI", "eglQueryAPI", "eglCreateContext",
        "eglDestroyContext", "eglQueryContext", "eglCreateWindowSurface",
        "eglCreatePlatformWindowSurface", "eglCreatePbufferSurface", "eglDestroySurface",
        "eglMakeCurrent", "eglGetCurrentContext", "eglGetCurrentDisplay",
        "eglGetCurrentSurface", "eglSwapBuffers", "eglSwapBuffersWithDamageKHR",
        "eglSwapInterval", "eglSurfaceAttrib", "eglQuerySurface", "eglWaitGL",
        "eglWaitNative", "eglWaitClient", "eglReleaseThread", "eglCreateImage",
        "eglCreateImageKHR", "eglDestroyImage", "eglDestroyImageKHR", "eglCreateSync",
        "eglCreateSyncKHR", "eglDestroySync", "eglDestroySyncKHR", "eglClientWaitSync",
        "eglClientWaitSyncKHR", "eglWaitSync", "eglWaitSyncKHR", "eglGetSyncAttrib",
        "eglGetSyncAttribKHR", "eglDupNativeFenceFDANDROID", "eglGetProcAddress",
    ],
    "libGLESv2_nx2.so": [
        "glActiveTexture", "glAttachShader", "glBindFramebuffer", "glBindTexture",
        "glBlitFramebuffer", "glCheckFramebufferStatus", "glClear", "glCompileShader",
        "glCreateProgram", "glCreateShader", "glDebugMessageCallback",
        "glDeleteFramebuffers", "glDeleteProgram", "glDeleteRenderbuffers",
        "glDeleteShader", "glDeleteTextures", "glDiscardFramebufferEXT",
        "glDrawArrays", "glDrawBuffers", "glDrawElements",
        "glEGLImageTargetRenderbufferStorageOES", "glEGLImageTargetTexture2DOES",
        "glFinish", "glFlush", "glFramebufferRenderbuffer", "glFramebufferTexture2D",
        "glGetActiveUniform", "glGetError", "glGetFramebufferAttachmentParameteriv",
        "glGetIntegerv", "glGetShaderSource", "glGetShaderiv", "glGetString",
        "glGetStringi", "glInvalidateFramebuffer", "glInvalidateSubFramebuffer",
        "glLinkProgram", "glReadBuffer", "glReadPixels", "glRenderbufferStorage",
        "glRenderbufferStorageMultisample", "glScissor", "glShaderSource",
        "glTexImage2D", "glTexParameteri", "glTexSubImage2D", "glUniform1i",
        "glUseProgram", "glViewport",
    ],
    "libGLESv1_CM_nx2.so": [
        "glActiveTexture", "glAlphaFunc", "glBindFramebufferOES", "glBindTexture",
        "glClear", "glClearColor", "glColor4f", "glColorPointer", "glDrawArrays",
        "glDrawElements", "glEGLImageTargetTexture2DOES", "glEnable",
        "glEnableClientState", "glFinish", "glFlush", "glFrustumf", "glGetError",
        "glGetIntegerv", "glGetString", "glLoadIdentity", "glLoadMatrixf",
        "glMatrixMode", "glOrthof", "glPopMatrix", "glPushMatrix", "glReadPixels",
        "glRotatef", "glScalef", "glScissor", "glTexCoordPointer", "glTexEnvf",
        "glTexImage2D", "glTranslatef", "glVertexPointer", "glViewport",
    ],
}

R_AARCH64_TLSDESC = 1031


def parse_bionic_libc_map(path):
    """Parse arm64-exported symbols from bionic's libc.map.txt."""
    syms = set()
    in_global = False
    arch_excl = {"arm", "x86", "x86_64", "riscv64"}
    with open(path, "r", encoding="utf-8") as f:
        for raw in f:
            line = raw.strip()
            if not line or line.startswith("#"):
                continue
            if line.endswith("{"):
                in_global = False
                continue
            if line == "global:":
                in_global = True
                continue
            if line == "local:" or line.startswith("};"):
                in_global = False
                continue
            if not in_global:
                continue
            m = re.match(r"^([A-Za-z_][A-Za-z0-9_]*)\s*;\s*(?:#\s*(.*))?$", line)
            if not m:
                continue
            sym, tags_str = m.group(1), (m.group(2) or "")
            tags = set(tags_str.split())
            if "platform-only" in tags or "apex" in tags:
                continue
            if "!arm64" in tags:
                continue
            present_arches = tags & (arch_excl | {"arm64"})
            if present_arches and "arm64" not in present_arches:
                continue
            syms.add(sym)
    return syms


def collect_exports(path):
    exports = set()
    with open(path, "rb") as f:
        elf = ELFFile(f)
        dynsym = elf.get_section_by_name(".dynsym")
        if dynsym:
            for sym in dynsym.iter_symbols():
                if sym.name and sym["st_shndx"] != "SHN_UNDEF" and sym["st_info"]["bind"] in ("STB_GLOBAL", "STB_WEAK"):
                    exports.add(sym.name)
    return exports


def check_one(path, bionic_syms, peer_exports, allow_peer):
    errors = []
    name = os.path.basename(path)
    with open(path, "rb") as f:
        elf = ELFFile(f)
        hdr = elf.header
        if hdr["e_ident"]["EI_CLASS"] != "ELFCLASS64":
            errors.append(f"{name}: not ELF64")
        if hdr["e_ident"]["EI_DATA"] != "ELFDATA2LSB":
            errors.append(f"{name}: not little-endian")
        if hdr["e_machine"] != "EM_AARCH64":
            errors.append(f"{name}: machine is {hdr['e_machine']}, expected EM_AARCH64")
        if hdr["e_type"] != "ET_DYN":
            errors.append(f"{name}: type is {hdr['e_type']}, expected ET_DYN")

        # Program headers: 16 KiB segment alignment, no RWX, no PT_TLS, non-exec stack.
        loads = []
        exec_ranges = []
        for seg in elf.iter_segments():
            ptype = seg["p_type"]
            flags = seg["p_flags"]
            if ptype == "PT_LOAD":
                loads.append(seg)
                if seg["p_align"] < 16384:
                    errors.append(f"{name}: PT_LOAD p_align={seg['p_align']} < 16384")
                if (seg["p_vaddr"] % 16384) != (seg["p_offset"] % 16384):
                    errors.append(
                        f"{name}: PT_LOAD vaddr {seg['p_vaddr']:#x} and offset "
                        f"{seg['p_offset']:#x} not 16 KiB congruent"
                    )
                if (flags & P_FLAGS.PF_W) and (flags & P_FLAGS.PF_X):
                    errors.append(f"{name}: RWX PT_LOAD segment at vaddr {seg['p_vaddr']:#x}")
                if flags & P_FLAGS.PF_X:
                    exec_ranges.append((seg["p_vaddr"], seg["p_vaddr"] + seg["p_memsz"]))
            elif ptype == "PT_TLS":
                errors.append(f"{name}: unexpected PT_TLS segment (driver uses pthread_getspecific)")
            elif ptype == "PT_GNU_STACK":
                if flags & P_FLAGS.PF_X:
                    errors.append(f"{name}: executable PT_GNU_STACK")

        # Verify no two PT_LOAD segments with different permissions share a 16 KiB page.
        page = 16384
        for i in range(len(loads)):
            for j in range(i + 1, len(loads)):
                a, b = loads[i], loads[j]
                if a["p_flags"] == b["p_flags"]:
                    continue
                a0 = a["p_vaddr"] & ~(page - 1)
                a1 = (a["p_vaddr"] + a["p_memsz"] + page - 1) & ~(page - 1)
                b0 = b["p_vaddr"] & ~(page - 1)
                b1 = (b["p_vaddr"] + b["p_memsz"] + page - 1) & ~(page - 1)
                if a0 < b1 and b0 < a1:
                    errors.append(f"{name}: PT_LOAD segments overlap within a 16 KiB page")

        # Dynamic section checks
        dyn = elf.get_section_by_name(".dynamic")
        if not dyn:
            errors.append(f"{name}: missing .dynamic section")
            return errors

        soname = None
        runpath = None
        needed = []
        has_hash = False
        has_gnu_hash = False
        has_textrel = False
        for tag in dyn.iter_tags():
            t = tag.entry.d_tag
            if t == "DT_SONAME":
                soname = tag.soname
            elif t == "DT_NEEDED":
                needed.append(tag.needed)
            elif t == "DT_RUNPATH":
                runpath = tag.runpath
            elif t == "DT_HASH":
                has_hash = True
            elif t == "DT_GNU_HASH":
                has_gnu_hash = True
            elif t == "DT_TEXTREL":
                has_textrel = True
            elif t == "DT_FLAGS" and (tag.entry.d_val & 0x4):
                has_textrel = True

        if soname != name:
            errors.append(f"{name}: DT_SONAME={soname!r}, expected {name!r}")
        if not has_hash:
            errors.append(f"{name}: missing SysV DT_HASH")
        if not has_gnu_hash:
            errors.append(f"{name}: missing DT_GNU_HASH")
        if has_textrel:
            errors.append(f"{name}: forbidden TEXTREL")

        allowed_needed = {"libc.so"}
        if allow_peer:
            allowed_needed.add("libGLESv2_nx2.so")
            if runpath != "$ORIGIN":
                errors.append(f"{name}: DT_RUNPATH={runpath!r}, expected '$ORIGIN'")
        for lib in needed:
            if lib not in allowed_needed:
                errors.append(f"{name}: disallowed DT_NEEDED {lib!r}")
        if "libc.so" not in needed:
            errors.append(f"{name}: missing DT_NEEDED 'libc.so'")

        # Check no glibc symbol versions
        verneed = elf.get_section_by_name(".gnu.version_r")
        if verneed:
            for vn, _ in verneed.iter_versions():
                errors.append(f"{name}: unexpected symbol version requirement from {vn.name!r}")

        # Check no TLSDESC relocations
        for sec in elf.iter_sections():
            if sec["sh_type"] in ("SHT_RELA", "SHT_REL"):
                for rel in sec.iter_relocations():
                    if rel["r_info_type"] == R_AARCH64_TLSDESC:
                        errors.append(f"{name}: unexpected R_AARCH64_TLSDESC relocation in {sec.name}")

        # Check no raw SVC instructions in executable sections (calls go through libc.so syscall())
        for sec in elf.iter_sections():
            if (sec["sh_flags"] & SH_FLAGS.SHF_EXECINSTR) and sec.data_size >= 4:
                data = sec.data()
                for off in range(0, len(data) - 3, 4):
                    insn = struct.unpack_from("<I", data, off)[0]
                    if (insn & 0xFFE0001F) == 0xD4000001:
                        errors.append(f"{name}: raw SVC instruction in {sec.name}+{off:#x}")

        # Verify every undefined symbol against bionic libc.map.txt (+ peer exports)
        dynsym = elf.get_section_by_name(".dynsym")
        if not dynsym:
            errors.append(f"{name}: missing .dynsym")
            return errors

        undef_libc = []
        undef_peer = []
        exported_funcs = {}
        for sym in dynsym.iter_symbols():
            if not sym.name:
                continue
            if sym["st_shndx"] == "SHN_UNDEF":
                if sym.name in bionic_syms:
                    undef_libc.append(sym.name)
                elif allow_peer and sym.name in peer_exports:
                    undef_peer.append(sym.name)
                else:
                    errors.append(f"{name}: undefined symbol NOT in bionic libc.map.txt: {sym.name}")
            elif sym["st_info"]["bind"] in ("STB_GLOBAL", "STB_WEAK"):
                exported_funcs[sym.name] = (sym["st_value"], sym["st_info"]["type"])

        # Ensure every exported function lives in an executable PT_LOAD segment.
        for sym_name, (addr, stype) in exported_funcs.items():
            if stype == "STT_FUNC":
                if not any(lo <= addr < hi for lo, hi in exec_ranges):
                    errors.append(f"{name}: exported function {sym_name} at {addr:#x} not in PF_X segment")

        # Ensure required API exports exist
        for req in REQUIRED_EXPORTS.get(name, []):
            if req not in exported_funcs:
                errors.append(f"{name}: missing required export {req}")

        print(f"OK {name}: SONAME={soname}, NEEDED={needed}, RUNPATH={runpath}, "
              f"hash=gnu+sysv, align>=16KiB, exports={len(exported_funcs)}")
        print(f"   libc.so symbols ({len(undef_libc)}): {', '.join(sorted(undef_libc))}")
        if undef_peer:
            print(f"   libGLESv2_nx2.so symbols ({len(undef_peer)}): {', '.join(sorted(undef_peer))}")

    return errors


def main():
    ap = argparse.ArgumentParser(description="Verify freestanding bionic AArch64 EGL/GLES .so files")
    ap.add_argument("--bionic-map", required=True, help="Path to android_bionic/libc/libc.map.txt")
    ap.add_argument("dir", help="Directory containing libGLESv2_nx2.so, libEGL_nx2.so, libGLESv1_CM_nx2.so")
    args = ap.parse_args()

    bionic_syms = parse_bionic_libc_map(args.bionic_map)
    if len(bionic_syms) < 500:
        print(f"FAIL: parsed only {len(bionic_syms)} symbols from {args.bionic_map}", file=sys.stderr)
        return 1

    gles2_path = os.path.join(args.dir, "libGLESv2_nx2.so")
    egl_path = os.path.join(args.dir, "libEGL_nx2.so")
    gles1_path = os.path.join(args.dir, "libGLESv1_CM_nx2.so")
    for p in (gles2_path, egl_path, gles1_path):
        if not os.path.isfile(p):
            print(f"FAIL: missing library {p}", file=sys.stderr)
            return 1

    gles2_exports = collect_exports(gles2_path)
    all_errors = []
    all_errors.extend(check_one(gles2_path, bionic_syms, set(), False))
    all_errors.extend(check_one(egl_path, bionic_syms, gles2_exports, True))
    all_errors.extend(check_one(gles1_path, bionic_syms, gles2_exports, True))

    if all_errors:
        for e in all_errors:
            print("FAIL:", e, file=sys.stderr)
        return 1
    print("ALL BIONIC ELF & SYMBOL CHECKS PASSED")
    return 0


if __name__ == "__main__":
    sys.exit(main())
