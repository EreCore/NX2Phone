/* SPDX-License-Identifier: GPL-2.0-or-later
 * Common test checks including the simulator's memory and thread accounts.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#ifndef WP43_CHECK_H
#define WP43_CHECK_H
#include "fiber.h"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(e) do { if (!(e)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #e); exit(1); } } while (0)
#define OK(e) do { int rc_ = (e); if (rc_) { fprintf(stderr, "FAIL %s: rc=%d\n", #e, rc_); exit(1); } } while (0)
#define U64(v) ((unsigned long long)(v))

static inline struct nx2p_fiber *launch(void (*fn)(void *), void *arg, int cls, const char *name)
{
	unsigned size = cls == NX2P_FC_KERNEL ? NX2P_FIBER_KERNEL_STACK : 0;
	struct nx2p_fiber *f = nx2p_fiber_create(fn, arg, size, cls, 1, name);
	CHECK(f);
	nx2p_fiber_run(f);
	return f;
}

static inline struct nx2p_fiber_stats stats(void)
{
	struct nx2p_fiber_stats s;
	nx2p_fiber_stats(&s);
	return s;
}

static inline void wait_parked(unsigned n)
{
	uint64_t end = nx2h_monotonic_ns() + 5000000000ULL;
	while (stats().parked != n) {
		CHECK(nx2h_monotonic_ns() < end);
		nx2h_sleep_ns(50000);
	}
}

static inline void check_balance(void)
{
	struct nx2p_fiber_stats s = stats();
	printf("workers_peak=%u parked_peak=%u parks=%llu wakes=%llu missed=%llu rescued=%llu\n",
	       s.workers_peak, s.parked_peak, U64(s.parks), U64(s.wakes), U64(s.missed), U64(s.rescued));
	CHECK(!s.fibers && !s.ready && !s.parked && s.parks == s.wakes);
	CHECK(!s.missed && !s.rescued && !s.refused);
}

static inline void check_resources(const struct nx2h_stats *before)
{
	struct nx2h_stats after;
	nx2h_stats(&after);
	CHECK(!nx2p_fiber_on());
	CHECK(before->threads == after.threads && !nx2h_running_threads());
	CHECK(before->mem_used == after.mem_used && before->mem_free == after.mem_free);
	CHECK(before->sysres_used == after.sysres_used && before->data_bytes == after.data_bytes);
	CHECK(before->data_maps == after.data_maps && before->image_maps == after.image_maps);
}
#endif
