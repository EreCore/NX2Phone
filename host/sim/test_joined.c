/* SPDX-License-Identifier: GPL-2.0-or-later
 * One block out of several pieces (joined.h), with a host that keeps account and can fail at each step.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include <stdio.h>
#include <string.h>
#include "../joined.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (0)
#define MB (1ULL << 20)

static struct { uint64_t a, len; int used, shown; uint64_t at, dst; } mem[64];
static int pieces, windows, fail_show, fail_map, maps;
static uint64_t sizes[64], next_at = 1ULL << 40;

static uint64_t take(uint64_t most, uint64_t least, uint64_t *len)
{
	int best = -1;
	for (int i = 0; i < pieces; i++)
		if (!mem[i].used && sizes[i] >= least && (best < 0 || sizes[i] > sizes[best]))
			best = i;
	if (best < 0)
		return 0;
	mem[best].used = 1;
	mem[best].len = *len = sizes[best] < most ? sizes[best] : most;
	return mem[best].a = (uint64_t)(best + 1) << 32;
}
static int piece(uint64_t a) { return (int)(a >> 32) - 1; }
static void give(uint64_t a, uint64_t len)
{
	const int i = piece(a);
	if (mem[i].used && mem[i].len == len && !mem[i].shown && !mem[i].dst)
		mem[i].used = 0;
}
static uint64_t window(uint64_t len, void **tag)
{
	*tag = &windows;
	windows++;
	return next_at += len + MB;
}
static void window_gone(uint64_t at, uint64_t len, void *tag) { windows -= tag == &windows && at && len; }
static int show(uint64_t at, uint64_t a, uint64_t len)
{
	const int i = piece(a);
	if (fail_show && !--fail_show)
		return NX2H_ERESOURCE;
	if (!mem[i].used || mem[i].len != len || mem[i].shown || mem[i].dst)
		return NX2H_EINVAL;
	mem[i].shown = 1;
	mem[i].at = at;
	return 0;
}
static int hide(uint64_t at, uint64_t a, uint64_t len)
{
	const int i = piece(a);
	if (!mem[i].shown || mem[i].at != at || mem[i].len != len)
		return NX2H_EINVAL;
	return mem[i].shown = 0;
}
static uint64_t covered;
static int map(uint64_t dst, uint64_t a, uint64_t len, const struct nx2h_range *r, int count)
{
	const int i = piece(a);
	if (fail_map && !--fail_map)
		return NX2H_EMAPS;
	if (mem[i].shown || mem[i].dst || count < 1)
		return NX2H_EINVAL;
	uint64_t end = 0;
	for (int k = 0; k < count; k++) {
		if (r[k].offset < end || !r[k].size)
			return NX2H_EINVAL;
		end = r[k].offset + r[k].size;
		covered += r[k].size * (uint64_t)r[k].prot;
	}
	mem[i].dst = dst;
	maps++;
	return end <= len ? 0 : NX2H_EINVAL;
}
static int unmap(uint64_t dst, uint64_t a, uint64_t len)
{
	const int i = piece(a);
	if (mem[i].dst != dst || mem[i].len != len)
		return NX2H_EINVAL;
	mem[i].dst = 0;
	maps--;
	return 0;
}
static const struct nx2_join_host host = { take, give, window, window_gone, show, hide, map, unmap };

static int clean(void)
{
	for (int i = 0; i < pieces; i++)
		CHECK(!mem[i].used && !mem[i].shown && !mem[i].dst);
	CHECK(!windows && !maps);
	return 0;
}

int main(void)
{
	const uint64_t s[] = { 70 * MB, 3 * MB, 49 * MB, 512 << 10, 20 * MB, 31 * MB };
	pieces = 6;
	memcpy(sizes, s, sizeof(s));
	const uint64_t len = 163 * MB + 4096;
	/* code, constants, and what is written to: the borders lie anywhere */
	const struct nx2h_range r[] = { { 0, 5 * MB, 1 }, { 5 * MB, 111 * MB, 5 }, { 116 * MB, 40 * MB, 1 }, { 156 * MB, 7 * MB + 4096, 3 } };
	const uint64_t sum = 5 * MB + 111 * MB * 5 + 40 * MB + (7 * MB + 4096) * 3;
	struct nx2_joined *j = nx2_join_make(&host, len, MB);
	CHECK(j && j->n == 4 && j->shown && j->len == len && j->p[0].len == 70 * MB && windows == 1);
	CHECK(!nx2_join_map(&host, j, 1ULL << 38, r, 4) && !j->shown && maps == 4 && covered == sum);
	CHECK(mem[piece(j->p[1].a)].dst == (1ULL << 38) + 70 * MB);
	CHECK(nx2_join_map(&host, j, 1ULL << 38, r, 4) == NX2H_EINVAL);      /* it is mapped */
	CHECK(!nx2_join_unmap(&host, j, 1ULL << 38) && j->shown && !maps);
	/* each step fails once: nothing is lost, and the block is as before */
	for (int step = 1; step <= 4; step++) {
		fail_map = step;
		CHECK(nx2_join_map(&host, j, 1ULL << 38, r, 4) == NX2H_EMAPS && j->shown && !maps);
	}
	covered = 0;
	CHECK(!nx2_join_map(&host, j, 1ULL << 37, r, 4) && covered == sum && !nx2_join_unmap(&host, j, 1ULL << 37));
	/* a library with 2 MiB between its parts: a piece may lie in there as a whole, and the console takes nothing without
	 * a range (libart.so in run 0074, and the program did not start) */
	const struct nx2h_range gap[] = { { 0, 5 * MB, 1 }, { 5 * MB, 60 * MB, 5 }, { 125 * MB, 38 * MB + 4096, 3 } };
	CHECK(!nx2_join_map(&host, j, 1ULL << 37, gap, 3) && maps == 4 && !nx2_join_unmap(&host, j, 1ULL << 37));
	/* mapped for good: the window is somebody else's from now on, and the block goes by its own name */
	uint64_t at = 0;
	void *tag = NULL;
	const uint64_t was = j->at;
	CHECK(!nx2_join_settle(j, &at, &tag) && j->at == was);                  /* it is still shown there */
	CHECK(!nx2_join_map(&host, j, 1ULL << 37, r, 4) && nx2_join_find(j, (void *)(uintptr_t)was) == j);
	CHECK(nx2_join_settle(j, &at, &tag) == j && at == was && !nx2_join_settle(j, &at, &tag));
	host.window_gone(at, len, tag);
	CHECK(!nx2_join_find(j, (void *)(uintptr_t)was) && nx2_join_find(j, j) == j);
	CHECK(!nx2_join_unmap(&host, j, 1ULL << 37) && !j->shown && !maps);
	nx2_join_free(&host, j);
	CHECK(!clean());
	for (int step = 1; step <= 4; step++) {
		fail_show = step;
		CHECK(!nx2_join_make(&host, len, MB) && !clean());
	}
	CHECK(!nx2_join_make(&host, 180 * MB, MB) && !clean());                  /* there is not so much */
	struct nx2_joined *list = NULL, *a = nx2_join_make(&host, 80 * MB, MB), *b = nx2_join_make(&host, 40 * MB, MB);
	CHECK(a && b);
	a->next = list;
	list = a;
	b->next = list;
	list = b;
	CHECK(nx2_join_find(list, (void *)(uintptr_t)a->at) == a && !nx2_join_find(list, (void *)(uintptr_t)(a->at + 4096)));
	nx2_join_unlink(&list, a);
	CHECK(list == b && !b->next && !nx2_join_find(list, (void *)(uintptr_t)a->at));
	nx2_join_free(&host, b);
	nx2_join_free(&host, a);
	CHECK(!clean());
	printf("joined: all good\n");
	return 0;
}
