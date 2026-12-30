/* SPDX-License-Identifier: GPL-2.0-or-later
 * Fibers: threads of guest and kernel that need a host thread only while
 * they compute. States, hand-over and lock order: docs/architecture.md
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * A fiber has a host stack of its own. When it has to wait it parks: its
 * registers are put aside and the host thread (a "worker") goes on with the
 * next fiber. Everything here can also be called by host threads that are no
 * fibers (kernel timer, disk, main thread); those sleep in the host instead.
 *
 * Compiled as part of kernel/lkl_host.c, the lowest user of it.
 */
#ifndef NX2P_FIBER_H
#define NX2P_FIBER_H

#include <stddef.h>
#include <stdint.h>

#include "nx2host.h"

struct nx2p_fiber;
struct nx2p_worker;

/* Order in the ready queue, best first.
 *   KERNEL   owns LKL's CPU or something the kernel waits for: all stands still until it runs
 *   RUNTIME  has been given a lock of the runtime
 *   URGENT   guest threads of programs that are seen or heard at once
 *   FRONT    guest threads that draw or answer what is on the screen (their nice value says so)
 *   NORMAL   every other guest thread
 *   BACK     guest threads that may take their time; after 100 ms they come first once */
enum { NX2P_FC_KERNEL = 0, NX2P_FC_RUNTIME, NX2P_FC_URGENT, NX2P_FC_FRONT, NX2P_FC_NORMAL, NX2P_FC_BACK, NX2P_FC_COUNT };

/* how a wait ended */
enum { NX2P_FW_WOKEN = 0, NX2P_FW_CHANGED, NX2P_FW_TIMEOUT, NX2P_FW_INTERRUPTED };

#define NX2P_FIBER_KERNEL_STACK (128u * 1024)
#define NX2P_FIBER_SLOTS 2              /* thread-local values of LKL (it uses one) */

/* ---- life ---- */
/* May this program use fibers at all? The same answer from first to last:
 * not with NX2P_FIBERS=0, and not when rt/sync/sync.c or rt/sys/dispatch.c
 * do not know them (then *why tells which). */
int nx2p_fiber_allowed(const char **why);
/* Starts the workers. 0, or -1: no fibers, everything stays on host threads. */
int nx2p_fiber_start(void);
/* After the last fiber: ends and joins every host thread made here and gives
 * all memory back. Returns how many fibers were still there (0: clean). */
int nx2p_fiber_stop(void);
int nx2p_fiber_on(void);                /* between start and stop */

/* A new fiber, not running yet. stack: bytes, 0: that of guest threads.
 * joinable: its end is waited for with nx2p_fiber_join, exactly once.
 * NULL: no memory. */
struct nx2p_fiber *nx2p_fiber_create(void (*fn)(void *), void *arg, uint32_t stack, int cls, int joinable, const char *name);
void nx2p_fiber_run(struct nx2p_fiber *f);
/* Gives back a fiber that never ran. */
void nx2p_fiber_discard(struct nx2p_fiber *f);
void nx2p_fiber_exit(void) __attribute__((noreturn));
int nx2p_fiber_join(struct nx2p_fiber *f);

/* The calling fiber, NULL on a host thread. */
struct nx2p_fiber *nx2p_fiber_self(void);
/* Who am I, for locks: a fiber or a host thread. Never 0, and the same on
 * every host thread the fiber comes to. Fibers have odd numbers. */
uint64_t nx2p_fiber_id(void);
struct nx2p_fiber *nx2p_fiber_of_id(uint64_t id);   /* NULL: a host thread's */
/* The host thread behind an id at this moment, 0: a fiber that is on none. */
nx2h_thread_t nx2p_fiber_host(uint64_t id);
void **nx2p_fiber_slot(struct nx2p_fiber *f, int i);
/* Called on the fiber when it ends with this slot in use (as for pthread keys). */
void nx2p_fiber_slot_end(int i, void (*fn)(void *));
void nx2p_fiber_class(struct nx2p_fiber *f, int cls);
int nx2p_fiber_host_class(int cls);     /* the class for nx2h_thread_class */
uint64_t nx2p_fiber_cpu_ns(const struct nx2p_fiber *f);   /* time it has been on a host thread */

/* ---- waiting ---- */
/* While *addr == expected: until nx2p_fiber_wake, the time is over (ns < 0:
 * never) or, if interruptible, nx2p_fiber_poke. Returns an NX2P_FW_ value.
 * No wake between the look at *addr and the sleep is lost, also when *addr
 * did not change. cls: its place in the ready queue afterwards. */
int nx2p_fiber_wait(volatile uint32_t *addr, uint32_t expected, int64_t ns, uint32_t bits, int cls, int interruptible);
/* Wakes at most count waiters whose bits match, longest wait first. Returns
 * how many: fibers and host threads. */
int nx2p_fiber_wake(volatile uint32_t *addr, int count, uint32_t bits);
/* Ends an interruptible wait. 1: it was in one. The caller has set before
 * what the guest's "interrupted" looks at. */
int nx2p_fiber_poke(struct nx2p_fiber *f);
void nx2p_fiber_sleep(uint64_t ns);
void nx2p_fiber_yield(void);

/* For rt/sync/sync.c: as nx2h_wait_on_address and nx2h_wake_address. */
int nx2p_wait_address(volatile uint32_t *addr, uint32_t expected, int64_t timeout_ns);
int nx2p_wake_address(volatile uint32_t *addr, int count);

/* ---- semaphore: every up goes to exactly one down, first come, first served ---- */
struct nx2p_rawlock { volatile uint32_t v; };
struct nx2p_waiter;
struct nx2p_fsem {
	struct nx2p_rawlock lock;
	volatile uint32_t count, waiting;
	struct nx2p_waiter *head, *tail;
};
void nx2p_fsem_init(struct nx2p_fsem *s, uint32_t count);
/* From a fiber the woken one is remembered, not queued: the caller promises
 * another nx2p_fsem_down, nx2p_fiber_exit or nx2p_fiber_flush right after. */
void nx2p_fsem_up(struct nx2p_fsem *s);
void nx2p_fsem_down(struct nx2p_fsem *s);
void nx2p_fiber_flush(void);
/* the same short lock of the host thread that the fibers themselves use */
void nx2p_raw_lock(struct nx2p_rawlock *l);
void nx2p_raw_unlock(struct nx2p_rawlock *l);

/* ---- the runtime's part of a switch (rt/proc/mn_pool.c) ----
 * worker_data: one pointer per worker, NULL at first, the runtime's. */
struct nx2p_fiber_guest_ops {
	/* the guest goes on on this host thread; waited: after a wait, not after a yield */
	void (*arrive)(void *guest, void **worker_data, uint64_t now, int waited);
	void (*depart)(void *guest, void *worker_data);
	int (*interrupted)(void *guest);
	int (*pinned)(void *guest);         /* must stay on its host thread */
	void (*worker_end)(void *worker_data);
	void (*tick)(void);                 /* every 100 ms, from a host thread, must not wait */
	size_t (*describe)(void *guest, char *out, size_t size);
};
void nx2p_fiber_guest_init(const struct nx2p_fiber_guest_ops *ops);
/* The calling fiber runs this guest thread from now on, NULL: none any more. */
void nx2p_fiber_guest(void *guest);
/* TPIDR_EL0 of the calling host thread, read now */
uint64_t nx2p_host_tp(void);

/* ---- numbers ---- */
struct nx2p_fiber_stats {
	uint32_t workers, workers_peak, idle;       /* host threads that run fibers */
	uint32_t fibers, fibers_peak, parked, parked_peak, ready;
	uint64_t switches, direct;                  /* all, and those from fiber to fiber */
	uint64_t parks, wakes, timeouts, pokes;     /* parks == wakes once nobody waits */
	uint64_t started, retired, refused;         /* workers; refused: the host gave no thread */
	uint64_t missed, rescued;                   /* found by the watchdog: must be 0 */
	uint64_t ready_max_ns;                      /* longest way from ready to running */
	uint32_t stack_guest, stack_guest_max, stack_kernel_max;   /* bytes; max: 0 when not measured */
	char stack_guest_who[32], stack_kernel_who[32];
};
void nx2p_fiber_stats(struct nx2p_fiber_stats *out);

#endif
