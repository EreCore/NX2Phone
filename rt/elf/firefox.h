/* SPDX-License-Identifier: GPL-2.0-or-later
 * Project maintainer: EreCore (Dean Schroeder)
 */
#ifndef NX2_FIREFOX_H
#define NX2_FIREFOX_H
#include <elf.h>
#include <stdint.h>

#define NX2_SYS_NURSERY_RESERVE 0x4e5830u
#define NX2_SYS_GC_COMMIT       0x4e5831u
#define NX2_SYS_MOZ_ABORT       0x4e5832u
#define NX2_SYS_MOZ_PUTENV_LO   0x4e53u   /* 0x4e40 + reg (x19..x28) */
#define NX2_SYS_MOZ_PUTENV_HI   0x4e5cu
#define NX2_NURSERY_BYTES (128ULL << 20)

extern const char nx2_gecko_default_prefs[];

/* Only the staged copy of the exact Arch aarch64 Firefox build. */
int nx2_nursery_rewrite(uint8_t *image, uint64_t span, uint64_t fingerprint);
int nx2_firefox_abort_rewrite(uint8_t *image, uint64_t span, uint64_t fingerprint);
/* Exact LibreWolf 162.0.1-1 linux-arm64 build (word-checked). */
int nx2_librewolf_nursery_rewrite(uint8_t *image, uint64_t span);
int nx2_librewolf_abort_rewrite(uint8_t *image, uint64_t span);
/* Any other libxul.so, found by what the two places look like. */
int nx2_gecko_nursery_rewrite(uint8_t *image, uint64_t span);
/* Generic libmozglue.so: stop mozalloc_abort() recursion and preserve MOZ_DEFAULT_PREFS. */
int nx2_mozglue_abort_rewrite(uint8_t *image, uint64_t span, const Elf64_Shdr *sh, int shnum);
int nx2_mozglue_putenv_rewrite(uint8_t *image, uint64_t span, const Elf64_Shdr *sh, int shnum);
#endif
