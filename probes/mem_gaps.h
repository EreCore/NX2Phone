/* SPDX-License-Identifier: GPL-2.0-or-later
 * Stream a sorted address map without storing a fixed number of holes.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#ifndef NX2P_MEM_GAPS_H
#define NX2P_MEM_GAPS_H

#include <stdint.h>

#define MEM_LOW_END (UINT64_C(1) << 32)
#define MEM_CHUNK (UINT64_C(32) << 20)
#define MEM_CHUNKS 8

struct mem_gaps {
	uint64_t cursor, first, total, largest, largest_base;
	unsigned count;
};

typedef void (*mem_gap_fn)(uint64_t begin, uint64_t end, void *arg);
int mem_occupied(struct mem_gaps *map, uint64_t begin, uint64_t end, mem_gap_fn gap, void *arg);
void mem_finish(struct mem_gaps *map, mem_gap_fn gap, void *arg);

struct mem_plan {
	uint64_t small, code, chunk[MEM_CHUNKS];
	unsigned count;
};

void mem_plan_gap(struct mem_plan *plan, uint64_t begin, uint64_t end);

struct mem_interval { uint64_t begin, end; };

/* Restrict candidates without changing the map reported by the kernel. */
void mem_plan_code(struct mem_plan *plan, uint64_t begin, uint64_t end, struct mem_interval aslr,
		   struct mem_interval alias, struct mem_interval heap);

#endif
