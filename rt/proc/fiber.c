/* SPDX-License-Identifier: GPL-2.0-or-later
 * Run guest and kernel stacks on a shared pool of host threads.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include "fiber.h"
#include "nx2p_log.h"

#include <limits.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#ifdef __SANITIZE_THREAD__
#include <sanitizer/tsan_interface.h>
#endif

#define GUEST_STACK (128u * 1024)   /* of a guest while it is in the runtime or the kernel */
#define WORKER_STACK (64u * 1024)
#define BUCKETS 256
#define MS 1000000ULL
#define IDLE_NS (5000 * MS)
#define TICK_NS (100 * MS)
#define HANDOFF_NS (16 * MS)
#define PAINT 0xa5
#define GUARD UINT64_C(0xa5a5a5a5a5a5a5a5)

static void failure(const char *where, int rc)
{
	nx2p_log(NX2P_RUNTIME, NX2P_K, "RT.FIBER", "FAIL", "%s: rc=%d", where, rc);
}

static void signal_one(volatile uint32_t *p)
{
	int rc = nx2h_wake_address(p, 1);
	if (rc < 0)
		failure("nx2h_wake_address", rc);
}

static void wait_word(volatile uint32_t *p, uint32_t value, int64_t ns)
{
	int rc = nx2h_wait_on_address(p, value, ns);
	if (rc && rc != NX2H_ETIMEDOUT)
		failure("nx2h_wait_on_address", rc);
}

/* State 2 passes the obligation to wake the next sleeper to the new owner. */
void nx2p_raw_lock(struct nx2p_rawlock *l)
{
	for (int i = 0; i < 32; ++i) {
		uint32_t zero = 0;
		if (!__atomic_load_n(&l->v, __ATOMIC_RELAXED) &&
		    __atomic_compare_exchange_n(&l->v, &zero, 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
			return;
	}
	while (__atomic_exchange_n(&l->v, 2, __ATOMIC_ACQUIRE))
		wait_word(&l->v, 2, -1);
}

void nx2p_raw_unlock(struct nx2p_rawlock *l)
{
	if (__atomic_exchange_n(&l->v, 0, __ATOMIC_RELEASE) == 2)
		signal_one(&l->v);
}

struct context {
#if defined(__aarch64__)
	uint64_t x19_to_x29[11], lr, sp, fpcr, d8_to_d15[8];
#else
	uint64_t sp, callee[6];
	uint32_t mxcsr;
	uint16_t cw;
#endif
#ifdef __SANITIZE_THREAD__
	void *tsan;
#endif
};

extern void nx2p_ctx_switch(struct context *from, struct context *to);

static inline void swap(struct context *from, struct context *to)
{
#ifdef __SANITIZE_THREAD__
	__tsan_switch_to_fiber(to->tsan, 0);
#endif
	nx2p_ctx_switch(from, to);
}

struct nx2p_waiter {
	struct nx2p_waiter *prev, *next;
	struct nx2p_fiber *fiber;             /* NULL: host waiter, private bell on its stack */
	volatile uint32_t *addr;
	uint32_t bits, bell;
	int cls, interruptible, result;
};

static struct bucket {
	struct nx2p_rawlock lock;
	struct nx2p_waiter *head, *tail;
} buckets[BUCKETS];

enum state { UNUSED, NEW, READY, RUNNING, PARKED, DEAD };
enum post { UNLOCK, REQUEUE, FINISH };

struct nx2p_fiber {
	/* These survive reuse. A late timer or poke may still be checking the stamp. */
	struct nx2p_fiber *all;
	_Atomic uint64_t stamp;
	_Atomic nx2h_thread_t host;
	struct context ctx;
	void (*fn)(void *);
	void *arg, *guest, *slot[NX2P_FIBER_SLOTS];
	unsigned char *stack;
	uint32_t size;
	int kernel, joinable, joining;
	uint32_t done;
	struct nx2p_waiter wait;
	uint64_t deadline;
	size_t heap_index;

	/* Pool lock. The running fiber alone changes its guest and slots. */
	enum state state;
	struct nx2p_worker *pin;
	struct nx2p_fiber *next;
	int cls, queued_class, waited;
	uint64_t since, cpu;
	const void *object;
	char name[32];
};

struct nx2p_worker {
	struct context loop;
	struct nx2p_fiber *current, *previous;
	enum post post;
	struct nx2p_rawlock *unlock;
	void *data;
	nx2h_thread_t handle, host;
	struct nx2p_worker *next, *idle_next;
	struct nx2p_fiber *handoff, *pinned, *resume;
	uint32_t bell;
	int idle, retire, ended;
};

struct stack {
	struct stack *next;
	uint32_t size;
};

struct queue { struct nx2p_fiber *head, *tail; };

/* Nest only in this direction: semaphore OR bucket -> timers -> pool.
 * In particular, no path from the pool to the address of a sleeper. */
static struct {
	struct nx2p_rawlock lock;
	struct nx2p_fiber **heap;
	size_t used, capacity, descriptors;
	uint64_t alarm;
} timers;

static struct {
	struct nx2p_rawlock lock;
	struct nx2p_fiber *all, *free;
	struct stack *stacks;
	struct queue queue[NX2P_FC_COUNT];
	struct nx2p_worker *workers, *idle;
	uint32_t pending, limit, fast;
	int stopping;
	struct nx2p_fiber_stats stats;
	nx2h_thread_t manager;
	uint32_t armed;
} pool;
static _Atomic int active;
static struct nx2p_fiber_guest_ops ops;
static void (*slot_end[NX2P_FIBER_SLOTS])(void *);
static _Thread_local struct nx2p_worker *volatile local_worker;

/* A caller may have changed TLS since its last call, even on the same stack. */
static __attribute__((noinline, noipa)) struct nx2p_worker *worker(void)
{
	return local_worker;
}

struct nx2p_fiber *nx2p_fiber_self(void)
{
	struct nx2p_worker *w = worker();
	return w ? w->current : NULL;
}

uint64_t nx2p_fiber_id(void)
{
	struct nx2p_fiber *f = nx2p_fiber_self();
	return f ? (uintptr_t)f | 1 : nx2h_thread_self() << 1;
}

struct nx2p_fiber *nx2p_fiber_of_id(uint64_t id)
{
	return id & 1 ? (struct nx2p_fiber *)(uintptr_t)(id - 1) : NULL;
}

nx2h_thread_t nx2p_fiber_host(uint64_t id)
{
	struct nx2p_fiber *f = nx2p_fiber_of_id(id);
	return f ? atomic_load(&f->host) : id >> 1;
}

void **nx2p_fiber_slot(struct nx2p_fiber *f, int i)
{
	return f && (unsigned)i < NX2P_FIBER_SLOTS ? &f->slot[i] : NULL;
}

void nx2p_fiber_slot_end(int i, void (*fn)(void *))
{
	if ((unsigned)i < NX2P_FIBER_SLOTS) {
		nx2p_raw_lock(&pool.lock);
		slot_end[i] = fn;
		nx2p_raw_unlock(&pool.lock);
	}
}

void nx2p_fiber_guest_init(const struct nx2p_fiber_guest_ops *o)
{
	nx2p_raw_lock(&pool.lock);
	ops = o ? *o : (struct nx2p_fiber_guest_ops){0};
	nx2p_raw_unlock(&pool.lock);
}

static int is_pinned(struct nx2p_fiber *f)
{
	return f->pin || (f->guest && ops.pinned && ops.pinned(f->guest));
}

void nx2p_fiber_guest(void *guest)
{
	struct nx2p_fiber *f = nx2p_fiber_self();
	if (!f || f->guest == guest)
		return;
	struct nx2p_worker *w = worker();
	int pin = is_pinned(f);
	if (f->guest && ops.depart)
		ops.depart(f->guest, w->data);
	nx2p_raw_lock(&pool.lock);
	if (pin) {
		f->pin = w;
		w->pinned = f;
	}
	f->guest = guest;
	nx2p_raw_unlock(&pool.lock);
	if (guest && ops.arrive)
		ops.arrive(guest, &w->data, nx2h_monotonic_ns(), 0);
}

int nx2p_fiber_host_class(int cls)
{
	return cls == NX2P_FC_KERNEL || cls == NX2P_FC_URGENT ? NX2H_URGENT : cls == NX2P_FC_FRONT ? NX2H_FRONT :
	       cls == NX2P_FC_BACK ? NX2H_BACK : NX2H_NORMAL;
}

static int priority(int cls) { return nx2p_fiber_host_class(cls); }

static int valid_class(int cls)
{
	return (unsigned)cls < NX2P_FC_COUNT ? cls : NX2P_FC_NORMAL;
}

static void set_name(struct nx2p_fiber *f, const char *name)
{
	size_t i = 0;
	while (name && name[i] && i + 1 < sizeof(f->name)) {
		f->name[i] = name[i];
		++i;
	}
	f->name[i] = 0;
}

void nx2p_fiber_class(struct nx2p_fiber *f, int cls)
{
	nx2p_raw_lock(&pool.lock);
	f->cls = valid_class(cls);
	if (f == nx2p_fiber_self())
		nx2h_thread_class(priority(f->cls));
	nx2p_raw_unlock(&pool.lock);
}

uint64_t nx2p_fiber_cpu_ns(const struct nx2p_fiber *f)
{
	nx2p_raw_lock(&pool.lock);
	uint64_t ns = f->cpu;
	if (f->state == RUNNING)
		ns += nx2h_monotonic_ns() - f->since;
	nx2p_raw_unlock(&pool.lock);
	return ns;
}

void nx2p_fiber_stats(struct nx2p_fiber_stats *out)
{
	nx2p_raw_lock(&pool.lock);
	*out = pool.stats;
	nx2p_raw_unlock(&pool.lock);
}

/* Only the transition from armed to disarmed needs a host call. The manager
 * arms itself BEFORE checking all sources, so a change cannot fall in a gap. */
static void notify_manager(void)
{
	if (__atomic_exchange_n(&pool.armed, 0, __ATOMIC_ACQ_REL))
		signal_one(&pool.armed);
}

static void notify_worker(struct nx2p_worker *w, int boost)
{
	if (boost)
		nx2h_thread_boost(w->host);
	__atomic_add_fetch(&w->bell, 1, __ATOMIC_RELEASE);
	signal_one(&w->bell);
}

static int first_class(void)
{
	/* whoever may take its time still gets some: it may hold what others wait for */
	const struct nx2p_fiber *back = pool.queue[NX2P_FC_BACK].head;
	if (back && !pool.queue[NX2P_FC_KERNEL].head && !pool.queue[NX2P_FC_RUNTIME].head &&
	    nx2h_monotonic_ns() - back->since > 100 * MS)
		return NX2P_FC_BACK;
	for (int i = 0; i < NX2P_FC_COUNT; ++i)
		if (pool.queue[i].head)
			return i;
	return NX2P_FC_COUNT;
}

static void assign_worker(int cls)
{
	if (pool.stats.ready <= pool.pending)
		return;
	struct nx2p_worker *w = pool.idle;
	if (w) {
		pool.idle = w->idle_next;
		--pool.stats.idle;
		w->idle = 0;
		++pool.pending;
		notify_worker(w, priority(cls));
	} else if (pool.stats.workers < pool.limit &&
		   (pool.stats.ready == pool.pending + 1 || cls == NX2P_FC_KERNEL)) {
		notify_manager();
	}
}

/* A pinned stack never enters a shared queue. Its worker cannot be stolen
 * even if another fiber becomes ready before it returns to the loop. */
static void enqueue(struct nx2p_fiber *f, int local)
{
	if (f->pin) {
		f->pin->resume = f;
		if (!local)
			notify_worker(f->pin, priority(f->queued_class));
		return;
	}
	struct queue *q = &pool.queue[f->queued_class];
	f->next = NULL;
	if (q->tail)
		q->tail->next = f;
	else
		q->head = f;
	q->tail = f;
	++pool.stats.ready;
	if (!local)
		assign_worker(f->queued_class);
}

static struct nx2p_fiber *take(struct nx2p_worker *w)
{
	if (w->pinned) {
		struct nx2p_fiber *f = w->resume;
		w->resume = NULL;
		return f;
	}
	int cls = first_class();
	if (cls == NX2P_FC_COUNT)
		return NULL;
	struct queue *q = &pool.queue[cls];
	struct nx2p_fiber *f = q->head;
	if (!(q->head = f->next))
		q->tail = NULL;
	--pool.stats.ready;
	return f;
}

static struct nx2p_fiber *take_handoff(struct nx2p_worker *w)
{
	struct nx2p_fiber *f = w->handoff;
	w->handoff = NULL;
	return f;
}

static void flush(struct nx2p_worker *w)
{
	if (w && w->handoff)
		enqueue(take_handoff(w), 0);
}

void nx2p_fiber_flush(void)
{
	struct nx2p_worker *w = worker();
	if (w) {
		nx2p_raw_lock(&pool.lock);
		flush(w);
		nx2p_raw_unlock(&pool.lock);
	}
}

/* Called once by the winner under the queue lock, after unlinking. */
static void wake(struct nx2p_waiter *q, int result, struct nx2p_worker *giver)
{
	struct nx2p_fiber *f = q->fiber;
	q->result = result;
	if (!f) {
		__atomic_store_n(&q->bell, 1, __ATOMIC_RELEASE);
		signal_one(&q->bell);
		return;
	}
	nx2p_raw_lock(&pool.lock);
	--pool.stats.parked;
	++pool.stats.wakes;
	pool.stats.timeouts += result == NX2P_FW_TIMEOUT;
	pool.stats.pokes += result == NX2P_FW_INTERRUPTED;
	f->state = READY;
	f->since = nx2h_monotonic_ns();
	f->queued_class = q->cls;
	if (giver && !f->pin && !giver->pinned) {
		flush(giver);
		giver->handoff = f;
	} else {
		enqueue(f, 0);
	}
	nx2p_raw_unlock(&pool.lock);
}

/* The free list keeps descriptors alive until stop. In particular neither
 * reuse nor a late timeout can reset the generation in stamp. */
static void recycle(struct nx2p_fiber *f)
{
	f->state = UNUSED;
	f->next = pool.free;
	pool.free = f;
	--pool.stats.fibers;
}

static void release_stack(struct nx2p_fiber *f)
{
#ifdef __SANITIZE_THREAD__
	__tsan_destroy_fiber(f->ctx.tsan);
#endif
	uint32_t n = 0;
	while (n < f->size && f->stack[n] == PAINT)
		++n;
	uint32_t used = f->size - n;
	nx2p_raw_lock(&pool.lock);
	struct nx2p_fiber_stats *s = &pool.stats;
	uint32_t *max = f->kernel ? &s->stack_kernel_max : &s->stack_guest_max;
	if (used > *max) {
		*max = used;
		memcpy(f->kernel ? s->stack_kernel_who : s->stack_guest_who, f->name, sizeof(f->name));
	}
	struct stack *stack = (struct stack *)f->stack;
	stack->size = f->size;
	stack->next = pool.stacks;
	pool.stacks = stack;
	f->stack = NULL;
	int join = f->joinable && f->state == DEAD;
	if (!join)
		recycle(f);
	nx2p_raw_unlock(&pool.lock);
	if (join) {
		__atomic_store_n(&f->done, 1, __ATOMIC_RELEASE);
		nx2p_fiber_wake(&f->done, 1, UINT32_MAX);
	}
}

/* Only here are all registers of the previous stack safe. After unlock a
 * different worker may already be running (or recycling) that very fiber. */
static void run_post(struct nx2p_worker *w)
{
	struct nx2p_fiber *prev = w->previous;
	w->previous = NULL;
	switch (w->post) {
	case UNLOCK:
		nx2p_raw_unlock(w->unlock);
		break;
	case REQUEUE:
		nx2p_raw_lock(&pool.lock);
		prev->state = READY;
		prev->queued_class = prev->cls;
		prev->since = nx2h_monotonic_ns();
		enqueue(prev, 1);
		if (!w->pinned)
			++pool.pending;
		nx2p_raw_unlock(&pool.lock);
		if (w->pinned)
			nx2h_yield();
		break;
	case FINISH:
		release_stack(prev);
		break;
	}
}

static void check_stack(struct nx2p_fiber *f)
{
	if (*(const volatile uint64_t *)f->stack == GUARD)
		return;
	char detail[192] = "";
	if (f->guest && ops.describe)
		ops.describe(f->guest, detail, sizeof(detail));
	nx2p_crash("fiber stack overflow", NULL, "fiber=%p name=%s stack=%u %s", (void *)f, f->name, f->size, detail);
	nx2h_exit(71);
}

static void dispatch(struct nx2p_worker *w, struct nx2p_fiber *f, uint64_t now)
{
	uint64_t delay = now - f->since;
	if (delay > pool.stats.ready_max_ns)
		pool.stats.ready_max_ns = delay;
	f->state = RUNNING;
	f->since = now;
	f->object = NULL;
	atomic_store(&f->host, w->host);
	w->current = f;
}

static void arrive(void)
{
	struct nx2p_worker *w = worker();
	if (w->previous)
		run_post(w);
	struct nx2p_fiber *f = w->current;
	check_stack(f);
	nx2h_thread_class(priority(f->queued_class));
	if (f->guest && ops.arrive)
		ops.arrive(f->guest, &w->data, f->since, f->waited);
}

static void suspend(enum post post, struct nx2p_rawlock *lock, const volatile void *object, int direct)
{
	struct nx2p_worker *w = worker();
	struct nx2p_fiber *f = w->current;
	check_stack(f);
	int pin = is_pinned(f);
	if (f->guest && ops.depart)
		ops.depart(f->guest, w->data);

	nx2p_raw_lock(&pool.lock);
	uint64_t now = nx2h_monotonic_ns();
	if (pin) {
		f->pin = w;
		w->pinned = f;
		w->retire = post == FINISH;
	}
	f->cpu += now - f->since;
	f->since = now;
	atomic_store(&f->host, 0);
	f->waited = post == UNLOCK;
	if (post == UNLOCK) {
		f->state = PARKED;
		f->object = (const void *)object;
		++pool.stats.parks;
		if (++pool.stats.parked > pool.stats.parked_peak)
			pool.stats.parked_peak = pool.stats.parked;
	} else if (post == FINISH) {
		f->state = DEAD;
		f->guest = NULL;
	}
	w->previous = f;
	w->current = NULL;
	w->post = post;
	w->unlock = lock;
	if (!direct || pin)
		flush(w);
	struct nx2p_fiber *next = take_handoff(w);
	if (next) {
		dispatch(w, next, now);
		++pool.stats.direct;
	}
	++pool.stats.switches;
	nx2p_raw_unlock(&pool.lock);
	swap(&f->ctx, next ? &next->ctx : &w->loop);
	/* All worker references above this point are now stale. */
	arrive();
}

void nx2p_fiber_yield(void)
{
	if (nx2p_fiber_self())
		suspend(REQUEUE, NULL, NULL, 0);
	else
		nx2h_yield();
}

void nx2p_fiber_exit(void)
{
	struct nx2p_fiber *f = nx2p_fiber_self();
	if (!f)
		nx2h_thread_exit();
	for (int round = 0; round < 4; ++round) {
		int ran = 0;
		for (int i = 0; i < NX2P_FIBER_SLOTS; ++i) {
			void *p = f->slot[i];
			if (!p)
				continue;
			nx2p_raw_lock(&pool.lock);
			void (*end)(void *) = slot_end[i];
			nx2p_raw_unlock(&pool.lock);
			if (end) {
				f->slot[i] = NULL;
				end(p);
				ran = 1;
			}
		}
		if (!ran)
			break;
	}
	suspend(FINISH, NULL, NULL, 1);
	__builtin_unreachable();
}

static void entry(void)
{
	arrive();
	struct nx2p_fiber *f = nx2p_fiber_self();
	f->fn(f->arg);
	nx2p_fiber_exit();
}

/* Reserve one heap slot per descriptor. There is no allocation on the path
 * to sleep, which can run under the kernel's CPU lock. */
static struct nx2p_fiber *new_descriptor(void)
{
	struct nx2p_fiber *f = calloc(1, sizeof(*f));
	if (!f)
		return NULL;
	nx2p_raw_lock(&timers.lock);
	if (timers.descriptors == timers.capacity) {
		size_t n = timers.capacity ? 2 * timers.capacity : 64;
		void *heap = realloc(timers.heap, (n + 1) * sizeof(*timers.heap));
		if (!heap) {
			nx2p_raw_unlock(&timers.lock);
			free(f);
			return NULL;
		}
		timers.heap = heap;
		timers.capacity = n;
	}
	++timers.descriptors;
	nx2p_raw_unlock(&timers.lock);
	nx2p_raw_lock(&pool.lock);
	f->all = pool.all;
	pool.all = f;
	nx2p_raw_unlock(&pool.lock);
	return f;
}

struct nx2p_fiber *nx2p_fiber_create(void (*fn)(void *), void *arg, uint32_t stack, int cls, int joinable, const char *name)
{
	if (!nx2p_fiber_on() || !fn || stack > UINT32_MAX - NX2H_PAGE) {
		failure("fiber_create", NX2H_EINVAL);
		return NULL;
	}
	uint32_t size = stack ? (stack + NX2H_PAGE - 1) & ~(NX2H_PAGE - 1) : GUEST_STACK;
	nx2p_raw_lock(&pool.lock);
	struct nx2p_fiber *f = pool.free;
	if (f)
		pool.free = f->next;
	struct stack **link = &pool.stacks;
	while (*link && (*link)->size != size)
		link = &(*link)->next;
	struct stack *s = *link;
	if (s)
		*link = s->next;
	nx2p_raw_unlock(&pool.lock);
	if (!s)
		s = nx2h_stage_alloc(size);
	if (!f && s)
		f = new_descriptor();
	if (!s || !f) {
		if (s)
			nx2h_stage_free(s, size);
		if (f) {
			nx2p_raw_lock(&pool.lock);
			f->next = pool.free;
			pool.free = f;
			nx2p_raw_unlock(&pool.lock);
		}
		failure("fiber stack or descriptor", NX2H_ENOMEM);
		return NULL;
	}
	memset(s, PAINT, size);
	uintptr_t top = (uintptr_t)s + size;
	struct context ctx = {0};
#if defined(__aarch64__)
	ctx.lr = (uintptr_t)entry;
	ctx.sp = top;
	__asm__ volatile("mrs %0, fpcr" : "=r"(ctx.fpcr));
#else
	ctx.sp = top - 16;
	*(uintptr_t *)ctx.sp = (uintptr_t)entry;
	__asm__ volatile("stmxcsr %0; fnstcw %1" : "=m"(ctx.mxcsr), "=m"(ctx.cw));
#endif
#ifdef __SANITIZE_THREAD__
	ctx.tsan = __tsan_create_fiber(0);
#endif
	nx2p_raw_lock(&pool.lock);
	f->ctx = ctx;
	f->stack = (unsigned char *)s;
	f->size = size;
	f->fn = fn;
	f->arg = arg;
	f->pin = NULL;
	f->guest = NULL;
	memset(f->slot, 0, sizeof(f->slot));
	f->kernel = cls == NX2P_FC_KERNEL;
	f->cls = valid_class(cls);
	f->joinable = joinable;
	f->joining = f->waited = 0;
	f->cpu = 0;
	f->object = NULL;
	f->since = nx2h_monotonic_ns();
	f->state = NEW;
	__atomic_store_n(&f->done, 0, __ATOMIC_RELAXED);
	set_name(f, name);
	if (++pool.stats.fibers > pool.stats.fibers_peak)
		pool.stats.fibers_peak = pool.stats.fibers;
	nx2p_raw_unlock(&pool.lock);
	return f;
}

void nx2p_fiber_run(struct nx2p_fiber *f)
{
	nx2p_raw_lock(&pool.lock);
	if (!f || f->state != NEW) {
		nx2p_raw_unlock(&pool.lock);
		failure("fiber_run", NX2H_EINVAL);
		return;
	}
	f->state = READY;
	f->since = nx2h_monotonic_ns();
	f->queued_class = f->cls;
	enqueue(f, 0);
	nx2p_raw_unlock(&pool.lock);
}

void nx2p_fiber_discard(struct nx2p_fiber *f)
{
	nx2p_raw_lock(&pool.lock);
	int valid = f && f->state == NEW && !f->joining;
	nx2p_raw_unlock(&pool.lock);
	if (valid)
		release_stack(f);
	else
		failure("fiber_discard", NX2H_EINVAL);
}

int nx2p_fiber_join(struct nx2p_fiber *f)
{
	nx2p_fiber_flush();
	nx2p_raw_lock(&pool.lock);
	if (!f || f == nx2p_fiber_self() || !f->joinable || f->joining || f->state == UNUSED) {
		nx2p_raw_unlock(&pool.lock);
		failure("fiber_join", NX2H_EINVAL);
		return -1;
	}
	f->joining = 1;
	nx2p_raw_unlock(&pool.lock);
	while (!__atomic_load_n(&f->done, __ATOMIC_ACQUIRE)) {
		int rc = nx2p_fiber_wait(&f->done, 0, -1, UINT32_MAX, NX2P_FC_RUNTIME, 0);
		if (rc != NX2P_FW_WOKEN && rc != NX2P_FW_CHANGED)
			failure("fiber_join wait", rc);
	}
	nx2p_raw_lock(&pool.lock);
	recycle(f);
	nx2p_raw_unlock(&pool.lock);
	return 0;
}

static void append(struct nx2p_waiter **head, struct nx2p_waiter **tail, struct nx2p_waiter *q)
{
	q->prev = *tail;
	if (*tail)
		(*tail)->next = q;
	else
		*head = q;
	*tail = q;
}

static void unlink_waiter(struct nx2p_waiter **head, struct nx2p_waiter **tail, struct nx2p_waiter *q)
{
	if (q->prev)
		q->prev->next = q->next;
	else
		*head = q->next;
	if (q->next)
		q->next->prev = q->prev;
	else
		*tail = q->prev;
}

/* Return with the queue locked again: a waker may still have the address
 * of this host thread's bell even after storing the result. */
static void host_wait(struct nx2p_rawlock *lock, struct nx2p_waiter *q, uint64_t deadline)
{
	nx2p_raw_unlock(lock);
	while (!__atomic_load_n(&q->bell, __ATOMIC_ACQUIRE)) {
		int64_t left = -1;
		if (deadline) {
			uint64_t now = nx2h_monotonic_ns();
			if (now >= deadline)
				break;
			left = (int64_t)(deadline - now);
		}
		wait_word(&q->bell, 0, left);
	}
	nx2p_raw_lock(lock);
}

void nx2p_fsem_init(struct nx2p_fsem *s, uint32_t count)
{
	*s = (struct nx2p_fsem){.count = count};
}

void nx2p_fsem_up(struct nx2p_fsem *s)
{
	struct nx2p_worker *w = worker();
	nx2p_raw_lock(&s->lock);
	struct nx2p_waiter *q = s->head;
	if (q) {
		unlink_waiter(&s->head, &s->tail, q);
		--s->waiting;
		if (!q->fiber) {   /* q lies on the stack of a host thread, which takes the lock again before it goes on */
			wake(q, NX2P_FW_WOKEN, NULL);
			q = NULL;
		}
	} else {
		++s->count;
	}
	/* First the lock, then a fiber that waits: it may free the semaphore at
	 * once, and nobody else can end its wait (no time limit, no poke). */
	nx2p_raw_unlock(&s->lock);
	if (q)
		wake(q, NX2P_FW_WOKEN, w && w->current ? w : NULL);
}

void nx2p_fsem_down(struct nx2p_fsem *s)
{
	struct nx2p_fiber *f = nx2p_fiber_self();
	struct nx2p_waiter host;
	nx2p_raw_lock(&s->lock);
	if (s->count) {
		--s->count;
		nx2p_raw_unlock(&s->lock);
		nx2p_fiber_flush();
		return;
	}
	struct nx2p_waiter *q = f ? &f->wait : &host;
	*q = (struct nx2p_waiter){.fiber = f, .cls = NX2P_FC_KERNEL};
	append(&s->head, &s->tail, q);
	++s->waiting;
	if (f) {
		suspend(UNLOCK, &s->lock, s, 1);
	} else {
		host_wait(&s->lock, q, 0);
		nx2p_raw_unlock(&s->lock);
	}
}

/* Binary min heap, one based. Waking a fiber cancels its timer in O(log n). */
static void heap_set(size_t i, struct nx2p_fiber *f)
{
	timers.heap[i] = f;
	f->heap_index = i;
}

static void heap_insert(size_t i, struct nx2p_fiber *f)
{
	while (i > 1 && f->deadline < timers.heap[i / 2]->deadline) {
		heap_set(i, timers.heap[i / 2]);
		i /= 2;
	}
	heap_set(i, f);
}

static void heap_remove(struct nx2p_fiber *f)
{
	size_t i = f->heap_index;
	if (!i)
		return;
	f->heap_index = 0;
	struct nx2p_fiber *last = timers.heap[timers.used--];
	if (last == f)
		return;
	while (2 * i <= timers.used) {
		size_t j = 2 * i;
		if (j < timers.used && timers.heap[j + 1]->deadline < timers.heap[j]->deadline)
			++j;
		if (last->deadline <= timers.heap[j]->deadline)
			break;
		heap_set(i, timers.heap[j]);
		i = j;
	}
	heap_insert(i, last);
}

static void arm_timer(struct nx2p_fiber *f, uint64_t deadline)
{
	nx2p_raw_lock(&timers.lock);
	f->deadline = deadline;
	heap_insert(++timers.used, f);
	if (deadline < timers.alarm) {
		timers.alarm = deadline;
		notify_manager();
	}
	nx2p_raw_unlock(&timers.lock);
}

static unsigned bucket_of(const volatile uint32_t *addr)
{
	uintptr_t a = (uintptr_t)addr >> 2;
	return (a ^ (a >> 10) ^ (a >> 19)) % BUCKETS;
}

/* Low bits encode a bucket or zero. Clearing them invalidates all observers
 * of this exact wait, including across recycling on the same address. */
#define BUCKET_MASK (2 * BUCKETS - 1ULL)

static void complete(struct bucket *b, struct nx2p_waiter *q, int result)
{
	unlink_waiter(&b->head, &b->tail, q);
	struct nx2p_fiber *f = q->fiber;
	if (f) {
		atomic_fetch_and(&f->stamp, ~BUCKET_MASK);
		if (f->deadline) {
			nx2p_raw_lock(&timers.lock);
			heap_remove(f);
			nx2p_raw_unlock(&timers.lock);
			f->deadline = 0;
		}
	}
	wake(q, result, NULL);
}

static int finish_wait(struct nx2p_fiber *f, uint64_t stamp, volatile uint32_t *addr)
{
	unsigned key = stamp & BUCKET_MASK;
	if (!key)
		return 0;
	struct bucket *b = &buckets[key - 1];
	nx2p_raw_lock(&b->lock);
	int found = atomic_load(&f->stamp) == stamp && (addr ? f->wait.addr == addr : f->wait.interruptible);
	if (found)
		complete(b, &f->wait, addr ? NX2P_FW_TIMEOUT : NX2P_FW_INTERRUPTED);
	nx2p_raw_unlock(&b->lock);
	return found;
}

static uint64_t expire_timers(uint64_t now)
{
	for (;;) {
		nx2p_raw_lock(&timers.lock);
		struct nx2p_fiber *f = timers.used ? timers.heap[1] : NULL;
		if (!f || f->deadline > now) {
			uint64_t alarm = timers.alarm = f ? f->deadline : UINT64_MAX;
			nx2p_raw_unlock(&timers.lock);
			return alarm;
		}
		uint64_t stamp = atomic_load(&f->stamp);
		volatile uint32_t *addr = f->wait.addr;
		heap_remove(f);
		nx2p_raw_unlock(&timers.lock);
		finish_wait(f, stamp, addr);
	}
}

int nx2p_fiber_poke(struct nx2p_fiber *f)
{
	/* A full RMW orders the caller's pending bit before sampling stamp.
	 * The waiter publishes stamp before sampling the pending bit. */
	return f ? finish_wait(f, atomic_fetch_or(&f->stamp, 0), NULL) : 0;
}

int nx2p_fiber_wait(volatile uint32_t *addr, uint32_t expected, int64_t ns, uint32_t bits, int cls, int interruptible)
{
	uint64_t deadline = ns > 0 ? nx2h_monotonic_ns() + ns : 0;
	struct nx2p_fiber *f = nx2p_fiber_self();
	struct nx2p_waiter host, *q = f ? &f->wait : &host;
	unsigned key = bucket_of(addr);
	struct bucket *b = &buckets[key];
	nx2p_raw_lock(&b->lock);
	if (__atomic_load_n(addr, __ATOMIC_ACQUIRE) != expected) {
		nx2p_raw_unlock(&b->lock);
		return NX2P_FW_CHANGED;
	}
	if (!ns) {
		nx2p_raw_unlock(&b->lock);
		return NX2P_FW_TIMEOUT;
	}
	*q = (struct nx2p_waiter){.fiber = f, .addr = addr, .bits = bits,
				  .cls = valid_class(cls), .interruptible = interruptible};
	append(&b->head, &b->tail, q);
	if (f) {
		atomic_fetch_add(&f->stamp, BUCKET_MASK + 1 + key + 1);
		if (interruptible && f->guest && ops.interrupted && ops.interrupted(f->guest)) {
			atomic_fetch_and(&f->stamp, ~BUCKET_MASK);
			unlink_waiter(&b->head, &b->tail, q);
			nx2p_raw_unlock(&b->lock);
			return NX2P_FW_INTERRUPTED;
		}
		if (deadline)
			arm_timer(f, deadline);
		suspend(UNLOCK, &b->lock, addr, 0);
	} else {
		host_wait(&b->lock, q, deadline);
		if (!__atomic_load_n(&q->bell, __ATOMIC_ACQUIRE)) {
			unlink_waiter(&b->head, &b->tail, q);
			q->result = NX2P_FW_TIMEOUT;
		}
		nx2p_raw_unlock(&b->lock);
	}
	return q->result;
}

int nx2p_fiber_wake(volatile uint32_t *addr, int count, uint32_t bits)
{
	struct bucket *b = &buckets[bucket_of(addr)];
	nx2p_raw_lock(&b->lock);
	int n = 0;
	for (struct nx2p_waiter *q = b->head, *next; q && n < count; q = next) {
		next = q->next;
		if (q->addr == addr && (q->bits & bits)) {
			complete(b, q, NX2P_FW_WOKEN);
			++n;
		}
	}
	nx2p_raw_unlock(&b->lock);
	return n;
}

int nx2p_wait_address(volatile uint32_t *addr, uint32_t expected, int64_t ns)
{
	if (!nx2p_fiber_on())
		return nx2h_wait_on_address(addr, expected, ns);
	int rc = nx2p_fiber_wait(addr, expected, ns, UINT32_MAX, NX2P_FC_RUNTIME, 0);
	return rc == NX2P_FW_TIMEOUT ? NX2H_ETIMEDOUT : 0;
}

int nx2p_wake_address(volatile uint32_t *addr, int count)
{
	if (!nx2p_fiber_on())
		return nx2h_wake_address(addr, count);
	return nx2p_fiber_wake(addr, count, UINT32_MAX);
}

void nx2p_fiber_sleep(uint64_t ns)
{
	struct nx2p_fiber *f = nx2p_fiber_self();
	if (!f) {
		nx2h_sleep_ns(ns);
		return;
	}
	uint32_t word = 0;
	nx2p_raw_lock(&pool.lock);
	int cls = f->cls;
	nx2p_raw_unlock(&pool.lock);
	int rc = nx2p_fiber_wait(&word, 0, ns > INT64_MAX ? INT64_MAX : (int64_t)ns, 0, cls, 0);
	if (rc != NX2P_FW_TIMEOUT)
		failure("fiber_sleep", rc);
}

/* Only an idle worker is on the free list. A notified worker is counted
 * against the backlog until it actually holds the pool lock again. */
static void idle_wait(struct nx2p_worker *w)
{
	w->idle_next = pool.idle;
	pool.idle = w;
	++pool.stats.idle;
	w->idle = 1;
	uint64_t end = nx2h_monotonic_ns() + IDLE_NS;
	while (w->idle && !pool.stopping) {
		uint32_t value = __atomic_load_n(&w->bell, __ATOMIC_RELAXED);
		int64_t left = -1;
		if (pool.stats.workers > 4) {
			uint64_t now = nx2h_monotonic_ns();
			if (now >= end) {
				w->retire = 1;
				break;
			}
			left = (int64_t)(end - now);
		}
		nx2p_raw_unlock(&pool.lock);
		wait_word(&w->bell, value, left);
		nx2p_raw_lock(&pool.lock);
	}
	if (!w->idle) {
		--pool.pending;
	} else {
		struct nx2p_worker **p = &pool.idle;
		while (*p != w)
			p = &(*p)->idle_next;
		*p = w->idle_next;
		--pool.stats.idle;
		w->idle = 0;
	}
}

static void work(void *arg)
{
	struct nx2p_worker *w = arg;
	local_worker = w;
#ifdef __SANITIZE_THREAD__
	w->loop.tsan = __tsan_get_current_fiber();
#endif
	nx2p_raw_lock(&pool.lock);
	w->host = nx2h_thread_self();
	--pool.pending;
	while (!pool.stopping && !w->retire) {
		struct nx2p_fiber *f = take(w);
		if (f) {
			dispatch(w, f, nx2h_monotonic_ns());
			++pool.stats.switches;
			nx2p_raw_unlock(&pool.lock);
			swap(&w->loop, &f->ctx);
			run_post(w);
			nx2p_raw_lock(&pool.lock);
			if (w->post == REQUEUE && !w->pinned)
				--pool.pending;
		} else if (w->pinned) {
			uint32_t value = __atomic_load_n(&w->bell, __ATOMIC_RELAXED);
			nx2p_raw_unlock(&pool.lock);
			wait_word(&w->bell, value, -1);
			nx2p_raw_lock(&pool.lock);
		} else {
			idle_wait(w);
		}
	}
	--pool.stats.workers;
	++pool.stats.retired;
	void (*end)(void *) = ops.worker_end;
	nx2p_raw_unlock(&pool.lock);
	if (end)
		end(w->data);
	local_worker = NULL;
	nx2p_raw_lock(&pool.lock);
	w->ended = 1;
	notify_manager();
	nx2p_raw_unlock(&pool.lock);
}

static void remove_worker(struct nx2p_worker *w)
{
	struct nx2p_worker **p = &pool.workers;
	while (*p != w)
		p = &(*p)->next;
	*p = w->next;
}

/* The manager is the only creator and reaper after start. Reserve the job
 * before thread_create: the child can run even before it returns. */
static int spawn(int initial)
{
	struct nx2p_worker *w = calloc(1, sizeof(*w));
	if (!w) {
		failure("allocate worker", NX2H_ENOMEM);
		return -1;
	}
	nx2p_raw_lock(&pool.lock);
	if (pool.stopping || (!initial && pool.stats.ready <= pool.pending)) {
		nx2p_raw_unlock(&pool.lock);
		free(w);
		return 0;
	}
	w->next = pool.workers;
	pool.workers = w;
	++pool.stats.workers;
	++pool.pending;
	nx2p_raw_unlock(&pool.lock);
	int rc = nx2h_thread_create(&w->handle, work, w, NULL, WORKER_STACK, -1);
	nx2p_raw_lock(&pool.lock);
	if (rc) {
		remove_worker(w);
		--pool.pending;
		--pool.stats.workers;
		++pool.stats.refused;
	} else {
		++pool.stats.started;
		if (pool.stats.workers > pool.stats.workers_peak)
			pool.stats.workers_peak = pool.stats.workers;
	}
	nx2p_raw_unlock(&pool.lock);
	if (rc) {
		free(w);
		failure("create worker", rc);
	}
	return rc;
}

static void join_host(nx2h_thread_t t)
{
	int rc = nx2h_thread_join(t);
	if (rc) {
		failure("join host thread", rc);
		/* Its stack may still be in use. */
		nx2h_exit(71);
	}
}

static void reap(struct nx2p_worker *w)
{
	join_host(w->handle);
	free(w);
}

static void manage(void *arg)
{
	(void)arg;
	nx2h_thread_class(2);
	uint64_t tick = nx2h_monotonic_ns() + TICK_NS, retry = 0, grow = 0;
	for (;;) {
		__atomic_store_n(&pool.armed, 1, __ATOMIC_RELEASE);
		uint64_t now = nx2h_monotonic_ns();
		uint64_t alarm = expire_timers(now);
		nx2p_raw_lock(&pool.lock);
		if (pool.stopping) {
			nx2p_raw_unlock(&pool.lock);
			return;
		}
		struct nx2p_worker *w;
		for (w = pool.workers; w && !w->ended; w = w->next) {
			if (w->handoff && now > w->handoff->since + HANDOFF_NS) {
				++pool.stats.rescued;
				flush(w);
				break;
			}
		}
		if (w) {
			int ended = w->ended;
			if (ended)
				remove_worker(w);
			nx2p_raw_unlock(&pool.lock);
			if (ended)
				reap(w);
			else
				NX2P_WARN(NX2P_RUNTIME, "RT.FIBER", "rescued delayed semaphore handoff");
			continue;
		}
		if (pool.idle && pool.stats.ready > pool.pending) {
			++pool.stats.missed;
			assign_worker(first_class());
			nx2p_raw_unlock(&pool.lock);
			NX2P_WARN(NX2P_RUNTIME, "RT.FIBER", "ready fiber with idle worker");
			continue;
		}
		void (*pulse)(void) = ops.tick;
		if (now >= tick) {
			tick = now + TICK_NS;
			if (pulse) {
				nx2p_raw_unlock(&pool.lock);
				pulse();
				continue;
			}
		}
		if (pulse && tick < alarm)
			alarm = tick;
		if (pool.stats.workers > pool.stats.idle && now + HANDOFF_NS / 2 < alarm)
			alarm = now + HANDOFF_NS / 2;
		int need = pool.stats.ready > pool.pending && pool.stats.workers < pool.limit;
		int fast = pool.stats.workers < pool.fast || pool.queue[NX2P_FC_KERNEL].head;
		uint64_t due = retry;
		if (need && !fast) {
			uint64_t waited = pool.queue[first_class()].head->since + MS;
			if (waited > due)
				due = waited;
			if (grow > due)
				due = grow;
		}
		uint32_t limit = pool.limit;
		nx2p_raw_unlock(&pool.lock);
		if (need && due <= now) {
			struct nx2h_stats st;
			nx2h_stats(&st);
			if (st.threads >= (int)limit || spawn(0))
				retry = nx2h_monotonic_ns() + TICK_NS;
			else if (!fast)
				grow = nx2h_monotonic_ns() + MS;
			continue;
		}
		if (need && due < alarm)
			alarm = due;
		now = nx2h_monotonic_ns();
		if (now < alarm)
			wait_word(&pool.armed, 1, alarm == UINT64_MAX ? -1 : (int64_t)(alarm - now));
	}
}

/* Standalone host/kernel programs need neither runtime component. A linked
 * legacy component must explicitly opt in before it can share workers. */
struct nx2_mutex;
struct nx2_thread;
extern void nx2_mutex_lock(struct nx2_mutex *) __attribute__((weak));
extern struct nx2_thread *nx2_dispatch(struct nx2_thread *) __attribute__((weak));
extern const int nx2p_sync_fibers __attribute__((weak));
extern const int nx2p_dispatch_fibers __attribute__((weak));

int nx2p_fiber_allowed(const char **why)
{
	static _Atomic(const char *) decision;
	const char *answer = atomic_load(&decision);
	if (!answer) {
		const char *v = getenv("NX2P_FIBERS");
		const char *reason = "";
		if (v && !strcmp(v, "0"))
			reason = "NX2P_FIBERS=0";
		else if (nx2_mutex_lock && (!&nx2p_sync_fibers || !nx2p_sync_fibers))
			reason = "rt/sync/sync.c lacks fiber support";
		else if (nx2_dispatch && (!&nx2p_dispatch_fibers || !nx2p_dispatch_fibers))
			reason = "rt/sys/dispatch.c lacks fiber support";
		atomic_compare_exchange_strong(&decision, &answer, reason);
		answer = atomic_load(&decision);
	}
	if (why)
		*why = *answer ? answer : NULL;
	return !*answer;
}

int nx2p_fiber_on(void)
{
	return atomic_load(&active);
}

int nx2p_fiber_start(void)
{
	const char *why;
	if (nx2p_fiber_on())
		return 0;
	if (!nx2p_fiber_allowed(&why)) {
		nx2p_log(NX2P_RUNTIME, NX2P_N, "RT.FIBER", "SKIP", "%s", why);
		return -1;
	}
	const struct nx2h_info *info = nx2h_info();
	int limit = info->thread_limit;
	if (!limit)
		limit = !strcmp(info->profile, "mkw") ? 300 : !strcmp(info->profile, "civ7") ? 64 : 128;
	pool.limit = limit > 10 ? limit - 10 : 1;
	pool.fast = info->cores + 2;
	pool.stats = (struct nx2p_fiber_stats){.stack_guest = GUEST_STACK};
	timers.alarm = UINT64_MAX;
	/* Guarantee progress even if the host refuses all further requests. */
	if (spawn(1))
		return -1;
	int rc = nx2h_thread_create(&pool.manager, manage, NULL, NULL, WORKER_STACK, -1);
	if (rc) {
		failure("create manager", rc);
		nx2p_fiber_stop();
		return -1;
	}
	atomic_store(&active, 1);
	return 0;
}

int nx2p_fiber_stop(void)
{
	nx2p_raw_lock(&pool.lock);
	int left = (int)pool.stats.fibers;
	pool.stopping = 1;
	notify_manager();
	for (struct nx2p_worker *w = pool.workers; w; w = w->next)
		notify_worker(w, 0);
	nx2p_raw_unlock(&pool.lock);
	if (pool.manager)
		join_host(pool.manager);
	while (pool.workers) {
		struct nx2p_worker *w = pool.workers;
		pool.workers = w->next;
		reap(w);
	}
	atomic_store(&active, 0);
	if (left)
		failure("fibers left at stop", left);
	while (pool.all) {
		struct nx2p_fiber *f = pool.all;
		pool.all = f->all;
		if (f->stack) {
#ifdef __SANITIZE_THREAD__
			__tsan_destroy_fiber(f->ctx.tsan);
#endif
			nx2h_stage_free(f->stack, f->size);
		}
		free(f);
	}
	while (pool.stacks) {
		struct stack *s = pool.stacks;
		pool.stacks = s->next;
		nx2h_stage_free(s, s->size);
	}
	free(timers.heap);
	timers = (typeof(timers)){0};
	pool = (typeof(pool)){0};
	memset(buckets, 0, sizeof(buckets));
	return left;
}
