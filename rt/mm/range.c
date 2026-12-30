/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copies between kernel, runtime and guests, page by page (range.h).
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include "range.h"

#include <limits.h>
#include <string.h>
#include <lkl.h>

#include "../rt.h"
#include "nx2h_pages.h"

#define PAGE 4096UL

/* kernel patch 0020: copy(context, kernel, guest, n, op) gives the number of bytes not copied */
typedef int (*lkl_guest_copy_t)(void *, void *, unsigned long, unsigned long, int);
extern long lkl_guest_syscall(long nr, long *args, lkl_guest_copy_t copy, void *context);

struct access {
	uint32_t who;
	const char *input;           /* of ours, readable for this one call */
	size_t len;
};

static int transfer(void *context, void *kernel, unsigned long addr, unsigned long n, int op)
{
	const struct access *a = context;
	const unsigned long in = (unsigned long)a->input;
	if (in && op == NX2H_PAGES_GET && addr >= in && n <= a->len && addr - in <= a->len - n) {
		memcpy(kernel, (const void *)addr, n);
		return 0;
	}
	if (n > INT_MAX)
		return INT_MAX;
	return (int)nx2h_pages_copy(a->who, kernel, addr, n, op);
}

uint64_t nx2_range_ok(struct nx2_proc *owner, uint64_t addr, uint64_t len, int write)
{
	return nx2h_pages_ok(nx2_mm_id(owner), addr, len, write);
}

int nx2_range_copy(struct nx2_proc *owner, void *local, uint64_t addr, size_t n, int to_guest)
{
	return nx2h_pages_copy(nx2_mm_id(owner), local, addr, n, to_guest ? NX2H_PAGES_PUT : NX2H_PAGES_GET) ? -NX2_EFAULT : 0;
}

/* The next bytes of a string, to the end of the page at most: how many, or 0. */
static size_t some(struct nx2_proc *owner, char *out, uint64_t addr, size_t room)
{
	size_t n = PAGE - (addr & (PAGE - 1));
	if (n > room)
		n = room;
	return nx2_range_copy(owner, out, addr, n, 0) ? 0 : n;
}

int nx2_range_string(struct nx2_proc *owner, char *out, uint64_t addr, size_t capacity)
{
	size_t at = 0;
	while (at < capacity) {
		size_t n = some(owner, out + at, addr + at, capacity - at);
		if (!n) {
			out[at] = 0;
			return -NX2_EFAULT;
		}
		if (memchr(out + at, 0, n))
			return 0;
		at += n;
	}
	if (capacity)
		out[capacity - 1] = 0;
	return -LKL_ENAMETOOLONG;
}

int nx2_range_string_ok(struct nx2_proc *owner, uint64_t addr)
{
	char b[512];
	for (size_t n; (n = some(owner, b, addr, sizeof(b))); addr += n)
		if (memchr(b, 0, n))
			return 1;
	return 0;
}

int nx2_range_vector_ok(struct nx2_proc *owner, uint64_t addr)
{
	uint64_t s = 0;
	for (; addr; addr += sizeof(s)) {   /* no list at all is an empty one, as on Linux */
		if (nx2_range_copy(owner, &s, addr, sizeof(s), 0))
			return 0;
		if (!s)
			break;
		if (!nx2_range_string_ok(owner, s))
			return 0;
	}
	return 1;
}

long nx2_range_syscall_input(struct nx2_proc *owner, long nr, long *args, const void *input, size_t len)
{
	struct access a = { nx2_mm_id(owner), input, len };
	return lkl_guest_syscall(nr, args, transfer, &a);
}

long nx2_range_syscall(struct nx2_proc *owner, long nr, long *args)
{
	return nx2_range_syscall_input(owner, nr, args, NULL, 0);
}
