/* SPDX-License-Identifier: GPL-2.0-or-later
 * Nearest-rank percentiles shared by the latency measurements.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#ifndef NX2P_MEM_STATS_H
#define NX2P_MEM_STATS_H

#include <stdint.h>
#include <stdlib.h>

struct mem_latency {
	uint64_t p50, p99, max;
};

static inline int mem_compare_ns(const void *a, const void *b)
{
	uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
	return (x > y) - (x < y);
}

/* Both ranks round up, e.g. p99 of 200 measurements is the 198th. */
static inline int mem_latency_summary(uint64_t *ns, size_t count, struct mem_latency *out)
{
	if (!count)
		return -1;
	qsort(ns, count, sizeof(*ns), mem_compare_ns);
	out->p50 = ns[(count - 1) / 2];
	out->p99 = ns[count - 1 - count / 100];
	out->max = ns[count - 1];
	return 0;
}

#endif
