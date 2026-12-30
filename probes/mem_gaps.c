/* SPDX-License-Identifier: GPL-2.0-or-later
 * Count holes below 4 GiB and select disjoint destinations for the low images.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include "mem_gaps.h"

static void add_gap(struct mem_gaps *map, uint64_t end, mem_gap_fn gap, void *arg)
{
	uint64_t begin = map->cursor;
	if (begin == end)
		return;
	if (!map->count)
		map->first = begin;
	map->count++;
	map->total += end - begin;
	if (end - begin > map->largest) {
		map->largest = end - begin;
		map->largest_base = begin;
	}
	gap(begin, end, arg);
}

int mem_occupied(struct mem_gaps *map, uint64_t begin, uint64_t end, mem_gap_fn gap, void *arg)
{
	if (end <= begin || begin < map->cursor)
		return -1;
	add_gap(map, begin < MEM_LOW_END ? begin : MEM_LOW_END, gap, arg);
	map->cursor = end < MEM_LOW_END ? end : MEM_LOW_END;
	return 0;
}

void mem_finish(struct mem_gaps *map, mem_gap_fn gap, void *arg)
{
	add_gap(map, MEM_LOW_END, gap, arg);
	map->cursor = MEM_LOW_END;
}

void mem_plan_gap(struct mem_plan *plan, uint64_t begin, uint64_t end)
{
	/* Leave room between mappings for Horizon's guards. The small test and
	 * the code test run separately and may reuse a large image's address. */
	const uint64_t guard = 65536;
	if (begin >= end || end > MEM_LOW_END)
		return;
	begin = (begin + 2 * guard - 1) & ~(guard - 1);
	if (end <= begin + guard)
		return;
	end -= guard;
	if (end - begin >= 8192 && !plan->code)
		plan->code = begin;
	if (end - begin >= (2u << 20) && !plan->small)
		plan->small = begin;
	while (plan->count < MEM_CHUNKS && begin + MEM_CHUNK <= end) {
		plan->chunk[plan->count++] = begin;
		begin += MEM_CHUNK + guard;
	}
}

void mem_plan_code(struct mem_plan *plan, uint64_t begin, uint64_t end, struct mem_interval aslr,
		   struct mem_interval alias, struct mem_interval heap)
{
	/* As in virtmemFindCodeMemory, exclude the alias and heap windows even
	 * where svcQueryMemory labels their as-yet unused pages unmapped. */
	if (begin < aslr.begin)
		begin = aslr.begin;
	if (end > aslr.end)
		end = aslr.end;
	struct mem_interval blocked[] = { alias.begin < heap.begin ? alias : heap, alias.begin < heap.begin ? heap : alias };
	for (int i = 0; i < 2; i++) {
		struct mem_interval r = blocked[i];
		if (r.begin >= r.end || r.end <= begin || r.begin >= end)
			continue;
		mem_plan_gap(plan, begin, r.begin);
		begin = r.end;
	}
	mem_plan_gap(plan, begin, end);
}
