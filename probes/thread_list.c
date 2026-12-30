/* SPDX-License-Identifier: GPL-2.0-or-later
 * M4 exercises the live thread budget, scheduler latencies and AArch64 context switches.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include "mem_common.h"
#include "mem_stats.h"
#include "thread_budget.h"
#include "thread_regs.h"

#include <errno.h>
#ifdef NX2_SWITCH2
#include "nx2p_plat.h"
#endif

#define THREAD NX2P_STAGE ".THREAD"
#define RESERVE 8
#define STACK_SIZE 65536
#define ROUND_TRIPS 10000
#define SLEEPS 500

static int budget(uint64_t *left)
{
	int rc = thread_free_count(left);
	if (rc)
		nx2p_log(NX2P_RUNTIME, NX2P_K, THREAD, "FAIL", "free thread query rc=%d", rc);
	return rc;
}

static int create(nx2h_thread_t *t, void (*fn)(void *), void *arg, uint64_t *elapsed)
{
	uint64_t start = nx2p_now_ns();
	int rc = nx2h_thread_create(t, fn, arg, NULL, STACK_SIZE, -1);
	if (elapsed)
		*elapsed = nx2p_now_ns() - start;
	if (rc)
		mem_host_error(THREAD, "nx2h_thread_create", rc);
	return rc;
}

static int join(nx2h_thread_t t)
{
	nx2p_beat();
	int rc = nx2h_thread_join(t);
	if (rc)
		mem_host_error(THREAD, "nx2h_thread_join", rc);
	return rc;
}

static int wake(volatile uint32_t *word, int count)
{
	int rc = nx2h_wake_address(word, count);
	if (rc < 0) {
		mem_host_error(THREAD, "nx2h_wake_address", rc);
		return rc;
	}
	return 0;   /* the other thread may already have seen the new value */
}

static volatile uint32_t release_workers;
static int park_error;
#ifdef NX2_SWITCH2
static volatile int initial_threads;

static int count_previous(void)
{
	/* libounce prepends each Thread at entry. Only the first new worker walks
	 * the older, still live threads. No thread list SVC is permitted here. */
	Thread *self = threadGetSelf();
	if (!self)
		return -1;
	int count = 0, main_seen = 0;
	for (Thread *t = self->next; t; t = t->next) {
		if (count >= 512 || !plat_readable((uint64_t)t, sizeof(*t)))
			return -1;
		main_seen |= t->handle == envGetMainThreadHandle();
		count++;
	}
	return main_seen ? count : -1;
}
#endif

static void park(void *first)
{
#ifdef NX2_SWITCH2
	if (first)
		__atomic_store_n(&initial_threads, count_previous(), __ATOMIC_RELEASE);
#endif
	while (!__atomic_load_n(&release_workers, __ATOMIC_ACQUIRE)) {
		int rc = nx2h_wait_on_address(&release_workers, 0, 100000000);
		if (rc && rc != NX2H_ETIMEDOUT) {
			__atomic_store_n(&park_error, rc, __ATOMIC_RELEASE);
			break;
		}
	}
}

static int capacity(void)
{
	struct nx2p_step s;
	nx2p_begin(&s, NX2P_RUNTIME, THREAD, "create waiting threads, leave %d slots free", RESERVE);
	uint64_t left;
	int rc = budget(&left);
	if (rc)
		return nx2p_end(&s, 0, (uint64_t)(int64_t)rc, "initial free thread count unavailable");
	uint64_t initial = left;
#ifdef NX2_SWITCH2
	initial_threads = 0;
	int used = 0;
#else
	struct nx2h_stats st;
	nx2h_stats(&st);
	int used = st.threads;
#endif
	static nx2h_thread_t workers[512];   /* Mario Kart World has 300; nx2host keeps track of as many as this */
	unsigned n = 0;
	uint64_t total = 0;
	release_workers = 0;
	park_error = 0;
	while (left > RESERVE) {
		if (mem_exit_wanted()) {
			rc = ECANCELED;
			break;
		}
		if (n == MEM_LEN(workers) || n >= initial - RESERVE) {
			rc = NX2H_ELIMIT;
			mem_host_error(THREAD, "thread accounting changed or tracking full", rc);
			break;
		}
		uint64_t elapsed = 0;
		rc = create(&workers[n], park, n ? NULL : &workers[0], &elapsed);
		if (rc)
			break;
		n++;
		total += elapsed;
#ifdef NX2_SWITCH2
		if (n == 1) {
			uint64_t start = nx2p_now_ns();
			while (!(used = __atomic_load_n(&initial_threads, __ATOMIC_ACQUIRE))) {
				if (mem_exit_wanted() || nx2p_now_ns() - start > 1000000000)
					break;
				nx2h_sleep_ns(100000);
			}
			if (used <= 0) {
				rc = nx2p_app_exit_wanted() ? ECANCELED : used < 0 ? EIO : ETIMEDOUT;
				nx2p_log(NX2P_RUNTIME, NX2P_K, THREAD, "FAIL", "cannot count existing threads rc=%d", rc);
				break;
			}
		}
#endif
		rc = budget(&left);
		if (rc || __atomic_load_n(&park_error, __ATOMIC_ACQUIRE))
			break;
	}
	__atomic_store_n(&release_workers, 1, __ATOMIC_RELEASE);
	if (n) {
		int err = wake(&release_workers, (int)n);
		if (err)
			rc = err;
	}
	for (unsigned i = 0; i < n; i++) {
		int err = join(workers[i]);
		if (err)
			rc = err;
	}
	int err = __atomic_load_n(&park_error, __ATOMIC_ACQUIRE);
	if (err) {
		mem_host_error(THREAD, "nx2h_wait_on_address (park)", err);
		rc = err;
	}
	if (n)
		nx2p_put_u64(THREAD, "m4.create_ns_avg", total / n, "ns");
	else
		mem_skip(NX2P_RUNTIME, THREAD, "no thread created, no creation time");
	nx2p_put_u64(THREAD, "m4.created", n, "");
#ifdef NX2_SWITCH2
	if (used <= 0) {
		mem_skip(NX2P_RUNTIME, THREAD, "no initial thread list, cannot compute m4.limit");
		if (!rc)
			rc = NX2H_ELIMIT;
	} else
#endif
		nx2p_put_u64(THREAD, "m4.limit", initial + used, "");
	return nx2p_end(&s, !rc, (uint64_t)(int64_t)rc, "used=%d free=%llu -> %llu created=%u",
			 used, MEM_U64(initial), MEM_U64(left), n);
}

/* Only the owner hands the turn to its peer. STOP also releases a peer
 * whose wake was lost, since every wait has a bounded timeout. */
enum { MAIN_TURN, PEER_TURN, STOP };
static volatile uint32_t turn;
static int peer_error;

static int wait_turn(uint32_t other)
{
	uint32_t current;
	while ((current = __atomic_load_n(&turn, __ATOMIC_ACQUIRE)) == other) {
		int rc = nx2h_wait_on_address(&turn, other, 250000000);
		if (rc) {
			mem_host_error(THREAD, "nx2h_wait_on_address (round trip)", rc);
			return rc;
		}
	}
	return current == STOP ? ECANCELED : 0;
}

static int pass_turn(uint32_t from, uint32_t to)
{
	/* A simultaneous timeout or cancellation owns STOP permanently. */
	if (!__atomic_compare_exchange_n(&turn, &from, to, 0, __ATOMIC_RELEASE, __ATOMIC_RELAXED))
		return ECANCELED;
	return wake(&turn, 1);
}

static void peer(void *arg)
{
	for (;;) {
		int rc = wait_turn(MAIN_TURN);
		if (!rc)
			rc = pass_turn(PEER_TURN, MAIN_TURN);
		if (rc == ECANCELED)
			return;
		if (rc) {
			__atomic_store_n(&turn, STOP, __ATOMIC_RELEASE);
			int err = wake(&turn, 1);
			peer_error = err ? err : rc;
			nx2p_thread_done();
			return;
		}
	}
}

static int ping_pong(void)
{
	static uint64_t samples[ROUND_TRIPS];
	struct nx2p_step s;
	nx2p_begin(&s, NX2P_RUNTIME, THREAD, "%d wait/wake round trips", ROUND_TRIPS);
	uint64_t left;
	int rc = budget(&left);
	if (rc || left <= RESERVE)
		return nx2p_end(&s, 0, rc ? rc : NX2H_ELIMIT, "no spare worker");
	turn = MAIN_TURN;
	peer_error = 0;
	nx2h_thread_t t;
	rc = create(&t, peer, NULL, NULL);
	if (rc)
		return nx2p_end(&s, 0, (uint64_t)(int64_t)rc, "start peer");
	unsigned n = 0;
	for (; n < ROUND_TRIPS; n++) {
		if (mem_exit_wanted()) {
			rc = ECANCELED;
			break;
		}
		uint64_t start = nx2p_now_ns();
		rc = pass_turn(MAIN_TURN, PEER_TURN);
		if (!rc)
			rc = wait_turn(PEER_TURN);
		if (rc)
			break;
		samples[n] = nx2p_now_ns() - start;
	}
	__atomic_store_n(&turn, STOP, __ATOMIC_RELEASE);
	int err = wake(&turn, 1);
	if (err)
		rc = err;
	err = join(t);
	if (err)
		rc = err;
	else if (peer_error)
		rc = peer_error;
	if (nx2p_end(&s, !rc, (uint64_t)(int64_t)rc, "%u round trips", n))
		return -1;
	struct mem_latency l;
	if (mem_latency_summary(samples, n, &l))
		return -1;
	nx2p_put_u64(THREAD, "m4.wake_ns_p50", l.p50, "ns");
	nx2p_put_u64(THREAD, "m4.wake_ns_p99", l.p99, "ns");
	nx2p_put_u64(THREAD, "m4.wake_ns_max", l.max, "ns");
	return 0;
}

static int sleep_latency(void)
{
	uint64_t samples[SLEEPS];
	struct nx2p_step s;
	nx2p_begin(&s, NX2P_RUNTIME, THREAD, "%d sleeps of 1 ms", SLEEPS);
	for (int i = 0; i < SLEEPS; i++) {
		if (mem_exit_wanted())
			return nx2p_end(&s, 0, ECANCELED, "exit requested after %d sleeps", i);
		uint64_t start = nx2p_now_ns();
#ifdef NX2_SWITCH2
		svcSleepThread(1000000);
#else
		nx2h_sleep_ns(1000000);
#endif
		samples[i] = nx2p_now_ns() - start;
	}
	struct mem_latency l;
	if (mem_latency_summary(samples, SLEEPS, &l))
		return nx2p_end(&s, 0, EINVAL, "empty sample");
	nx2p_put_u64(THREAD, "m4.sleep1ms_ns_p50", l.p50, "ns");
	nx2p_put_u64(THREAD, "m4.sleep1ms_ns_p99", l.p99, "ns");
	return nx2p_end(&s, 1, 0, NULL);
}

#ifdef __aarch64__
struct reg_worker {
	nx2h_thread_t t;
	unsigned number;
	volatile uint32_t ready;
	int result;
};
static volatile uint32_t reg_stop;

static void register_worker(void *arg)
{
	struct reg_worker *w = arg;
	uint64_t pattern = UINT64_C(0x9e3779b97f4a7c15) * w->number;
	/* Only the rounding, flush-to-zero and default-NaN bits. Never enable FP traps. */
	w->result = thread_regs_asm(pattern, (uint64_t)w->number << 22, &reg_stop, &w->ready);
}

static int registers(void)
{
	static struct reg_worker workers[15];
	struct nx2p_step s;
	int cores = nx2h_info()->cores;
	nx2p_begin(&s, NX2P_RUNTIME, THREAD, "preserve x18, TPIDR_EL0, v0-v31 and FPCR for 2 s on %d cores", cores);
	if (cores <= 0 || (unsigned)cores >= MEM_LEN(workers))
		return nx2p_end(&s, 0, EINVAL, "cannot assign distinct FPCR values");
	unsigned n = 0;
	int rc = 0;
	reg_stop = 0;
	while (n <= (unsigned)cores) {
		uint64_t left;
		rc = budget(&left);
		if (rc)
			break;
		if (mem_exit_wanted() || left <= RESERVE) {
			rc = left <= RESERVE ? NX2H_ELIMIT : ECANCELED;
			break;
		}
		struct reg_worker *w = &workers[n];
		*w = (struct reg_worker){ .number = n + 1 };
		rc = create(&w->t, register_worker, w, NULL);
		if (rc)
			break;
		n++;
	}
	uint64_t start = nx2p_now_ns();
	for (unsigned i = 0; !rc && i < n; i++) {
		while (!__atomic_load_n(&workers[i].ready, __ATOMIC_ACQUIRE)) {
			if (mem_exit_wanted() || nx2p_now_ns() - start > 1000000000) {
				rc = nx2p_app_exit_wanted() ? ECANCELED : ETIMEDOUT;
				break;
			}
			nx2h_sleep_ns(1000000);
		}
	}
	start = nx2p_now_ns();
	while (!rc && nx2p_now_ns() - start < 2000000000) {
		if (mem_exit_wanted()) {
			rc = ECANCELED;
			break;
		}
		nx2h_sleep_ns(10000000);
	}
	__atomic_store_n(&reg_stop, 1, __ATOMIC_RELEASE);
	unsigned checked = 0, x18 = 0, tp = 0, kept = 0, fpcr = 0, scratch = 0, preempted = 0;
	for (unsigned i = 0; i < n; i++) {
		int err = join(workers[i].t);
		if (err) {
			rc = err;
			continue;
		}
		int r = workers[i].result;
		if (r < 0) {
			nx2p_log(NX2P_RUNTIME, NX2P_K, THREAD, "FAIL", "worker %u scheduler syscall rc=%d", i, r);
			rc = r;
			continue;
		}
		checked++;
		x18 += !!(r & 1);
		tp += !!(r & 2);
		kept += !!(r & 4);
		fpcr += !!(r & 8);
		scratch += !!(r & 16);
		preempted += !!(r & 32);
	}
	nx2p_put_u64(THREAD, "m4.regs_checked", checked, "");
	nx2p_put_u64(THREAD, "m4.regs_bad_x18", x18, "");
	nx2p_put_u64(THREAD, "m4.regs_bad_tpidr", tp, "");
	nx2p_put_u64(THREAD, "m4.regs_bad_preempted", preempted, "");
	nx2p_put_u64(THREAD, "m4.regs_bad_kept", kept, "");
	/* no fault: what a system call may change under the calling convention */
	nx2p_put_u64(THREAD, "m4.svc_changes_fpcr", fpcr, "");
	nx2p_put_u64(THREAD, "m4.svc_changes_vectors", scratch, "");
	return nx2p_end(&s, !rc && !x18 && !tp && !preempted && !kept, (uint64_t)(int64_t)rc, "checked %u workers", checked);
}
#endif

static int thread_run(void)
{
	int bad = capacity();
	if (!mem_exit_wanted())
		bad |= ping_pong();
	if (!mem_exit_wanted())
		bad |= sleep_latency();
#ifdef __aarch64__
	if (!mem_exit_wanted())
		bad |= registers();
#else
	mem_skip(NX2P_RUNTIME, THREAD, "AArch64 register test unavailable on this host");
#endif
	return bad || mem_exit_wanted() ? -1 : 0;
}

const struct nx2p_probe nx2p_probes_thread[] = {
	{ "M4", THREAD, "Threads, wake-up times and registers", NX2P_RUNTIME, thread_run },
	{ 0 },
};
