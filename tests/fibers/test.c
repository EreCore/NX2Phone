/* SPDX-License-Identifier: GPL-2.0-or-later
 * Check switch, park, direct semaphore delivery and host resource balance.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include "fiber.h"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(e) do { if (!(e)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #e); exit(1); } } while (0)
#define OK(e) do { int rc_ = (e); if (rc_) { fprintf(stderr, "FAIL %s: rc=%d\n", #e, rc_); exit(1); } } while (0)

static struct nx2p_fsem sem[2];
static uint32_t word;

static void ping(void *arg)
{
	int i = *(int *)arg;
	uint64_t id = nx2p_fiber_id();
	CHECK(id & 1);
	CHECK(nx2p_fiber_of_id(id) == nx2p_fiber_self());
	for (int k = 0; k < 10000; ++k) {
		nx2p_fsem_down(&sem[i]);
		CHECK(nx2p_fiber_id() == id);
		CHECK(nx2p_fiber_host(id) == nx2h_thread_self());
		nx2p_fsem_up(&sem[1 - i]);
	}
}

static void sleeper(void *arg)
{
	(void)arg;
	CHECK(nx2p_fiber_wait(&word, 1, -1, 1, NX2P_FC_NORMAL, 0) == NX2P_FW_CHANGED);
	CHECK(nx2p_fiber_wait(&word, 0, 1000000, 1, NX2P_FC_NORMAL, 0) == NX2P_FW_TIMEOUT);
	nx2p_fiber_yield();
	CHECK(nx2p_fiber_wait(&word, 0, -1, 2, NX2P_FC_NORMAL, 0) == NX2P_FW_WOKEN);
	CHECK(nx2p_fiber_wait(&word, 0, -1, 2, NX2P_FC_NORMAL, 1) == NX2P_FW_INTERRUPTED);
}

int main(void)
{
	OK(nx2h_init());
	struct nx2h_stats before, after;
	nx2h_stats(&before);
	OK(nx2p_fiber_start());
	struct nx2p_fiber *f = nx2p_fiber_create(sleeper, NULL, 0, NX2P_FC_NORMAL, 1, "sleep");
	CHECK(f);
	nx2p_fiber_run(f);
	while (!nx2p_fiber_wake(&word, 1, 2))
		nx2h_sleep_ns(10000);
	while (!nx2p_fiber_poke(f))
		nx2h_sleep_ns(10000);
	OK(nx2p_fiber_join(f));
	struct nx2p_fiber *pair[2];
	int index[] = {0, 1};
	for (int i = 0; i < 2; ++i)
		nx2p_fsem_init(&sem[i], i);
	for (int i = 0; i < 2; ++i) {
		pair[i] = nx2p_fiber_create(ping, &index[i], NX2P_FIBER_KERNEL_STACK, NX2P_FC_KERNEL, 1, "ping");
		CHECK(pair[i]);
		nx2p_fiber_run(pair[i]);
	}
	for (int i = 0; i < 2; ++i)
		OK(nx2p_fiber_join(pair[i]));
	struct nx2p_fiber_stats st;
	nx2p_fiber_stats(&st);
	printf("parks=%llu wakes=%llu direct=%llu\n", (unsigned long long)st.parks,
	       (unsigned long long)st.wakes, (unsigned long long)st.direct);
	CHECK(!st.fibers && !st.ready && !st.parked && st.parks == st.wakes && st.direct > 0);
	CHECK(st.timeouts == 1 && st.pokes == 1 && !st.missed && !st.rescued);
	OK(nx2p_fiber_stop());
	nx2h_stats(&after);
	CHECK(before.threads == after.threads && before.mem_used == after.mem_used && before.sysres_used == after.sysres_used);
	OK(nx2h_fini());
	return 0;
}
