/* SPDX-License-Identifier: GPL-2.0-or-later
 * The window below 4 GiB (WP13/WP23): the Java runtime keeps 32-bit references,
 * so the heaps and boot images of all its processes must lie there.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#ifndef NX2P_LOW_H
#define NX2P_LOW_H
#include <stdint.h>

#define NX2P_LOW_END 0x100000000ULL
/* What a Java program takes there in one piece when it starts: its heap at its largest (dalvik.vm.heapsize), and a little */
#define NX2P_LOW_HEAP (200ULL << 20)

struct nx2p_low_info {
	uint64_t reserved;      /* address space the window has in all */
	uint64_t largest;       /* biggest free piece */
	unsigned heaps;         /* so many NX2P_LOW_HEAP fit into all free pieces */
	uint64_t committed;     /* memory in use there */
	int pieces;             /* the free parts the console left us, usually one or two */
};

/* Once, before the first guest: takes every free range below 4 GiB. 0, or a
 * negative nx2h error; NX2H_ENOSPACE when less than min bytes are free. */
int nx2p_low_init(uint64_t min);
void nx2p_low_info(struct nx2p_low_info *i);
/* Whether [addr, addr + len) lies inside the low-4GiB window's host ranges. */
int nx2p_low_has(uint64_t addr, uint64_t len);
/* Address space only, no memory: mmap(PROT_NONE) with an address below 4 GiB.
 * Tries want first; falls back to another free range if want is taken. 0: no room. */
uint64_t nx2p_low_reserve(uint64_t want, uint64_t len, uint64_t align, int pid);
/* Exact reservation only (MAP_FIXED_NOREPLACE / hole claim): 0 if free and claimed,
 * NX2H_ENOSPACE if occupied or outside the window. */
int nx2p_low_claim(uint64_t exact, uint64_t len, int pid);
/* Memory for a part of a reservation (mprotect to read/write), and back
 * (mprotect PROT_NONE, munmap). Contents are zero after fresh commit. */
int nx2p_low_commit(uint64_t addr, uint64_t len);
int nx2p_low_decommit(uint64_t addr, uint64_t len);
/* Zeroes live committed pages in [addr, addr + len) (madvise MADV_DONTNEED). */
void nx2p_low_zero(uint64_t addr, uint64_t len);
/* Committed physical bytes currently backing [addr, addr + len). */
uint64_t nx2p_low_committed_in(uint64_t addr, uint64_t len);
void nx2p_low_release(uint64_t addr, uint64_t len, int pid);
void nx2p_low_release_pid(int pid);     /* the process is gone */
#endif
