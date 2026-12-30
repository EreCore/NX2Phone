/* SPDX-License-Identifier: GPL-2.0-or-later
 * Check that a guest futex wake reaches an unpooled thread when fibers are disabled.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include <stdio.h>
#include "rt.h"
#include "proc/fiber.h"

static struct nx2_proc process;
static struct nx2_thread waiter = { .proc = &process };
static uint32_t word;
static long result;

static void wait_for_wake(void *arg)
{
	/* A value change would hide a missing wake at the next internal timeout. */
	const uint64_t timeout[2] = { 1, 0 };
	(void)arg;
	result = nx2_futex(&waiter, &word, 0, 0, (uintptr_t)timeout, NULL, 0);
}

static int check(int op)
{
	struct nx2_thread caller = { .proc = &process };
	nx2h_thread_t t;
	int rc = nx2h_thread_create(&t, wait_for_wake, NULL, NULL, 128 * 1024, -1);
	if (rc) {
		fprintf(stderr, "FAIL create=%d\n", rc);
		return 1;
	}

	/* waiting_on is published just before the host wait. Retry across that gap. */
	long n = 0;
	int control = 0;
	uint64_t end = nx2h_monotonic_ns() + 500000000;
	while (!n && nx2h_monotonic_ns() < end) {
		if (__atomic_load_n(&waiter.waiting_on, __ATOMIC_ACQUIRE) == &word)
			n = nx2_futex(&caller, &word, op, 1, 0, NULL, 1);
		if (!n)
			nx2h_sleep_ns(1000000);
	}
	if (!n)
		control = nx2h_wake_address(&word, 1);
	rc = nx2h_thread_join(t);
	if (rc) {
		fprintf(stderr, "FAIL join=%d\n", rc);
		return -1;
	}
	int failed = n != 1 || result || control;
	printf("%s op=%d wake=%ld host_rescue=%d wait=%ld\n", failed ? "FAIL" : "OK", op, n, control, result);
	return failed;
}

int main(void)
{
	int rc = nx2h_init();
	if (rc) {
		fprintf(stderr, "FAIL init=%d\n", rc);
		return 1;
	}
	int failed = 0;
	if (nx2p_fiber_allowed(NULL) || nx2p_fiber_on()) {
		fprintf(stderr, "FAIL expected NX2P_FIBERS=0\n");
		failed = 1;
	} else {
		int first = check(1);
		failed = first != 0;
		if (first >= 0)
			failed |= check(10) != 0;
	}
	rc = nx2h_fini();
	if (rc)
		fprintf(stderr, "FAIL fini=%d\n", rc);
	return failed || rc;
}
