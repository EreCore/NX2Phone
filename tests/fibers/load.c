/* SPDX-License-Identifier: GPL-2.0-or-later
 * Verify mass parking, measure direct handoffs and repeat a complete pool lifetime.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include "check.h"
#include <string.h>

enum { PARKED = 1500, SWITCHES = 1000000 };
static uint32_t word;

static void park(void *arg)
{
	(void)arg;
	uint64_t id = nx2p_fiber_id();
	CHECK(nx2p_fiber_of_id(id) == nx2p_fiber_self());
	CHECK(nx2p_fiber_wait(&word, 0, -1, 1, NX2P_FC_NORMAL, 0) == NX2P_FW_WOKEN);
	CHECK(id == nx2p_fiber_id());
	CHECK(nx2p_fiber_host(id) == nx2h_thread_self());
}

static void mass(void)
{
	struct nx2p_fiber *f[PARKED];
	for (int i = 0; i < PARKED; ++i)
		f[i] = launch(park, NULL, NX2P_FC_NORMAL, "mass");
	wait_parked(PARKED);
	struct nx2p_fiber_stats p = stats();
	printf("parked=%u workers=%u peak=%u\n", p.parked, p.workers, p.workers_peak);
	CHECK(p.parked == PARKED && p.workers_peak <= 12 && !p.ready);
	CHECK(nx2p_fiber_wake(&word, PARKED, 2) == 0);
	CHECK(nx2p_fiber_wake(&word, PARKED, 1) == PARKED);
	for (int i = 0; i < PARKED; ++i)
		OK(nx2p_fiber_join(f[i]));
	CHECK(stats().parks == PARKED);
}

static struct nx2p_fsem sem[2];
static uint64_t start, elapsed;

static void ping(void *arg)
{
	int i = *(int *)arg;
	nx2p_fsem_down(&sem[i]);
	if (!i)
		start = nx2h_monotonic_ns();
	for (int k = 0; k < SWITCHES / 2; ++k) {
		nx2p_fsem_up(&sem[1 - i]);
		if (i && k + 1 == SWITCHES / 2)
			return;  /* final handoff via exit */
		nx2p_fsem_down(&sem[i]);
	}
	elapsed = nx2h_monotonic_ns() - start;
}

static void pingpong(void)
{
	int index[] = {0, 1};
	struct nx2p_fiber *pair[2];
	for (int i = 0; i < 2; ++i) {
		nx2p_fsem_init(&sem[i], 0);
		pair[i] = launch(ping, &index[i], NX2P_FC_KERNEL, "ping");
	}
	wait_parked(2);
	nx2p_fsem_up(&sem[0]);
	for (int i = 0; i < 2; ++i)
		OK(nx2p_fiber_join(pair[i]));
	struct nx2p_fiber_stats s = stats();
	printf("pingpong switches=%u direct=%llu time_ns=%llu ns/switch=%.2f\n",
	       SWITCHES, U64(s.direct), U64(elapsed), (double)elapsed / SWITCHES);
	/* on a busy PC the watchdog gives a few of them to other workers */
	CHECK(s.direct >= SWITCHES - SWITCHES / 1000 && elapsed && s.stack_kernel_max);
}

static void cycle(void)
{
	struct nx2p_fiber *unused = nx2p_fiber_create(park, NULL, 0, NX2P_FC_NORMAL, 0, "discard");
	CHECK(unused);
	nx2p_fiber_discard(unused);
	struct nx2p_fiber *f = launch(park, NULL, NX2P_FC_NORMAL, "cycle");
	wait_parked(1);
	CHECK(nx2p_wake_address(&word, 1) == 1);
	OK(nx2p_fiber_join(f));
	CHECK(!stats().fibers && stats().wakes == 1 && stats().parks == 1);
}

int main(int argc, char **argv)
{
	CHECK(argc == 2);
	OK(nx2h_init());
	struct nx2h_stats before;
	nx2h_stats(&before);
	int n = !strcmp(argv[1], "cycle") ? 100 : 1;
	for (int i = 0; i < n; ++i) {
		OK(nx2p_fiber_start());
		if (n > 1)
			cycle();
		else if (!strcmp(argv[1], "mass"))
			mass();
		else if (!strcmp(argv[1], "pingpong"))
			pingpong();
		else
			CHECK(0);
		if (i + 1 == n)
			check_balance();
		OK(nx2p_fiber_stop());
		check_resources(&before);
	}
	printf("OK %s cycles=%d\n", argv[1], n);
	OK(nx2h_fini());
	return 0;
}
