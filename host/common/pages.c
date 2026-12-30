/* SPDX-License-Identifier: GPL-2.0-or-later
 * The table behind nx2h_pages.h: a word for every page a guest may use.
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * After the reference Codex wrote and tested for it (tests/wp03
 * in its branch): a word holds owner, rights and how many copies use the page
 * right now. Tables of 512 pages hang in a hash and are never freed, so
 * looking one up needs no lock.
 */
#include "nx2h_pages.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "nx2host.h"

enum { BUCKETS = 4096, PER_LEAF = 512 };
#define SHIFT 12
#define PAGE_SIZE ((uint64_t)1 << SHIFT)
#define RIGHTS UINT64_C(3)
#define PIN UINT64_C(4)
#define PINS UINT64_C(0xfffffffc)

_Static_assert(ATOMIC_POINTER_LOCK_FREE == 2 && ATOMIC_LLONG_LOCK_FREE == 2, "looking up must not take a lock");
_Static_assert((int)NX2H_PAGES_R == (int)NX2H_PROT_R && (int)NX2H_PAGES_W == (int)NX2H_PROT_W, "one set of rights");

struct leaf {
	uint64_t base;
	struct leaf *next;
	_Atomic uint64_t page[PER_LEAF];   /* owner 32 bits, copies 30, rights 2 */
};
static _Atomic(struct leaf *) bucket[BUCKETS];

static struct leaf *look(struct leaf *l, uint64_t base)
{
	while (l && l->base != base)
		l = l->next;
	return l;
}

static _Atomic(struct leaf *) *bucket_of(uint64_t base) { return &bucket[(base ^ base >> 12 ^ base >> 24) % BUCKETS]; }

static struct leaf *leaf_of(uint64_t addr)
{
	uint64_t base = addr >> SHIFT >> 9;
	return look(atomic_load_explicit(bucket_of(base), memory_order_acquire), base);
}

static struct leaf *leaf_make(uint64_t addr)
{
	uint64_t base = addr >> SHIFT >> 9;
	_Atomic(struct leaf *) *b = bucket_of(base);
	struct leaf *first = atomic_load_explicit(b, memory_order_acquire), *l = look(first, base), *mine;
	if (l || !(mine = calloc(1, sizeof(*mine))))
		return l;
	mine->base = base;
	do {
		if ((l = look(first, base))) {   /* another thread was faster */
			free(mine);
			return l;
		}
		mine->next = first;
	} while (!atomic_compare_exchange_weak_explicit(b, &first, mine, memory_order_acq_rel, memory_order_acquire));
	return mine;
}

/* A copy holds a page for 4 KiB at most and needs nothing we could have. Its
 * thread may be one of lower priority on our core, though: let it run. */
static void unused(_Atomic uint64_t *cell)
{
	for (int i = 0; atomic_load_explicit(cell, memory_order_acquire) & PINS; i++)
		if (i > 64)
			nx2h_sleep_ns(20000);
}

/* the word becomes owner and rights; copies under way that need more are waited for */
static void put(_Atomic uint64_t *cell, uint64_t old, uint32_t owner, uint64_t rights)
{
	uint64_t new;
	do
		new = rights ? (uint64_t)owner << 32 | (old & PINS) | rights : old & PINS;
	while (!atomic_compare_exchange_weak_explicit(cell, &old, new, memory_order_acq_rel, memory_order_relaxed));
	if ((old & RIGHTS & ~rights) && (old & PINS))
		unused(cell);
}

/* the pages of [addr, end) in the table of addr: at .. at + n */
static unsigned part(uint64_t addr, uint64_t end, unsigned *at)
{
	*at = addr >> SHIFT & (PER_LEAF - 1);
	uint64_t left = (end - addr + PAGE_SIZE - 1) >> SHIFT;
	return left < PER_LEAF - *at ? (unsigned)left : PER_LEAF - *at;
}

int nx2h_pages_set(uint64_t addr, uint64_t len, unsigned rights, uint32_t owner)
{
	const uint64_t start = addr & ~(PAGE_SIZE - 1), end = addr + len;
	unsigned at, n;
	for (uint64_t a = start; rights && a < end; a += (uint64_t)n << SHIFT) {
		n = part(a, end, &at);
		if (!leaf_make(a))
			return NX2H_ENOMEM;
	}
	for (uint64_t a = start; a < end; a += (uint64_t)n << SHIFT) {
		struct leaf *l = leaf_of(a);
		n = part(a, end, &at);
		for (unsigned i = at; l && i < at + n; i++) {
			uint64_t old = atomic_load_explicit(&l->page[i], memory_order_relaxed);
			if ((old & ~PINS) != ((uint64_t)owner << 32 | rights))
				put(&l->page[i], old, owner, rights);
		}
	}
	return 0;
}

static void lower(uint64_t addr, uint64_t len, unsigned rights, int any, uint32_t owner)
{
	const uint64_t end = addr + len;
	unsigned at, n;
	for (uint64_t a = addr & ~(PAGE_SIZE - 1); a < end; a += (uint64_t)n << SHIFT) {
		struct leaf *l = leaf_of(a);
		n = part(a, end, &at);
		for (unsigned i = at; l && i < at + n; i++) {
			uint64_t old = atomic_load_explicit(&l->page[i], memory_order_relaxed);
			if ((old & RIGHTS & ~(uint64_t)rights) && (any || old >> 32 == owner))
				put(&l->page[i], old, (uint32_t)(old >> 32), old & rights);
		}
	}
}

void nx2h_pages_clear(uint64_t addr, uint64_t len, uint32_t owner) { lower(addr, len, 0, 0, owner); }
void nx2h_pages_limit(uint64_t addr, uint64_t len, unsigned rights) { lower(addr, len, rights & RIGHTS, 1, 0); }

static int allowed(uint64_t word, uint32_t who, unsigned need)
{
	return (word & need) && (word >> 32 == NX2H_PAGES_ALL || word >> 32 == who);
}

static int pin(_Atomic uint64_t *cell, uint32_t who, unsigned need)
{
	uint64_t word = atomic_load_explicit(cell, memory_order_relaxed);
	do
		if (!allowed(word, who, need) || (word & PINS) == PINS)
			return 0;
	while (!atomic_compare_exchange_weak_explicit(cell, &word, word + PIN, memory_order_acquire, memory_order_relaxed));
	return 1;
}

size_t nx2h_pages_copy(uint32_t who, void *local, uint64_t addr, size_t n, int op)
{
	char *buf = local;
	if (addr < PAGE_SIZE || n > UINT64_MAX - addr)
		return n;
	while (n) {
		struct leaf *l = leaf_of(addr);
		_Atomic uint64_t *cell = l ? &l->page[addr >> SHIFT & (PER_LEAF - 1)] : NULL;
		size_t len = PAGE_SIZE - (addr & (PAGE_SIZE - 1));
		if (!cell || !pin(cell, who, op == NX2H_PAGES_GET ? NX2H_PAGES_R : NX2H_PAGES_W))
			return n;
		if (len > n)
			len = n;
		if (op == NX2H_PAGES_GET)
			memcpy(buf, (const void *)(uintptr_t)addr, len);
		else if (op == NX2H_PAGES_PUT)
			memcpy((void *)(uintptr_t)addr, buf, len);
		else
			memset((void *)(uintptr_t)addr, 0, len);
		atomic_fetch_sub_explicit(cell, PIN, memory_order_release);
		buf = buf ? buf + len : NULL;
		addr += len;
		n -= len;
	}
	return 0;
}

size_t nx2h_pages_ok(uint32_t who, uint64_t addr, size_t n, int write)
{
	size_t ok = 0;
	if (addr < PAGE_SIZE || n > UINT64_MAX - addr)
		return 0;
	while (ok < n) {
		struct leaf *l = leaf_of(addr + ok);
		if (!l || !allowed(atomic_load_explicit(&l->page[(addr + ok) >> SHIFT & (PER_LEAF - 1)], memory_order_relaxed), who,
				   write ? NX2H_PAGES_W : NX2H_PAGES_R))
			break;
		ok += PAGE_SIZE - ((addr + ok) & (PAGE_SIZE - 1));
	}
	return ok < n ? ok : n;
}
