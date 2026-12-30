/* SPDX-License-Identifier: GPL-2.0-or-later
 * host/blocks.h against a plain list: random blocks come and go, the ones
 * around a removed one are still found, and the table says when it is full. */
#include <stdio.h>
#include <stdlib.h>
#include "../blocks.h"

#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); return 1; } } while (0)

static struct nx2_blocks t;
static struct { uint64_t a, len; } list[NX2_BLOCKS_MAX];
static int n;

static int same(void)
{
	int used = 0;
	CHECK(t.n == n);
	for (int i = 0; i < NX2_BLOCKS_SLOTS; i++)
		used += t.s[i].addr != 0;
	CHECK(used == n);
	for (int i = 0; i < n; i++) {
		int s = nx2_blocks_find(&t, list[i].a);
		CHECK(s >= 0 && t.s[s].addr == list[i].a && t.s[s].len == list[i].len);
	}
	return 0;
}

int main(void)
{
	srand(26);
	CHECK(nx2_blocks_find(&t, 0x1000) < 0 && nx2_blocks_find(&t, 0) < 0 && nx2_blocks_add(&t, 0, 1) < 0);
	/* as on the console: page addresses in one block of 8 GiB, thousands at a time */
	for (int round = 0; round < 400000; round++) {
		int grow = n < 200 || (n < 9000 && rand() % 100 < (round / 50000 % 2 ? 40 : 60));
		if (grow) {
			uint64_t a = 0x15c100000ULL + ((uint64_t)(rand() % (1 << 21)) << 12), len = (uint64_t)(1 + rand() % 64) << 12;
			int there = nx2_blocks_find(&t, a) >= 0;
			CHECK(nx2_blocks_add(&t, a, len) == (there ? -1 : 0));
			if (!there) {
				list[n].a = a;
				list[n++].len = len;
			}
		} else {
			int i = rand() % n, s = nx2_blocks_find(&t, list[i].a);
			CHECK(s >= 0 && t.s[s].len == list[i].len);
			nx2_blocks_remove(&t, s);
			CHECK(nx2_blocks_find(&t, list[i].a) < 0);
			list[i] = list[--n];
		}
		if (!(round % 20000) && same())
			return 1;
	}
	if (same())
		return 1;
	/* a run of entries with one home that goes past the end of the table */
	while (n) {
		nx2_blocks_remove(&t, nx2_blocks_find(&t, list[n - 1].a));
		n--;
	}
	for (uint64_t a = 0x1000; n < 40; a += 0x1000)
		if (nx2_blocks_home(a) >= NX2_BLOCKS_SLOTS - 3 || nx2_blocks_home(a) < 3) {
			CHECK(!nx2_blocks_add(&t, a, a));
			list[n].a = list[n].len = a;
			n++;
		}
	while (n) {
		int i = rand() % n;
		nx2_blocks_remove(&t, nx2_blocks_find(&t, list[i].a));
		list[i] = list[--n];
		if (same())
			return 1;
	}
	/* full */
	for (uint64_t a = 1; a <= NX2_BLOCKS_MAX; a++)
		CHECK(!nx2_blocks_add(&t, a << 12, a));
	CHECK(nx2_blocks_add(&t, (uint64_t)(NX2_BLOCKS_MAX + 1) << 12, 1) == -1 && t.n == NX2_BLOCKS_MAX);
	for (uint64_t a = 1; a <= NX2_BLOCKS_MAX; a++)
		CHECK(nx2_blocks_find(&t, a << 12) >= 0);
	puts("blocks ok");
	return 0;
}
