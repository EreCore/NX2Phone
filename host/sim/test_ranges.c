/* SPDX-License-Identifier: GPL-2.0-or-later
 * Project maintainer: EreCore (Dean Schroeder) */
#include "../ranges.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)

static int same(const struct nx2_range *p, int n, const struct nx2_range *want, int k)
{
	return n == k && !memcmp(p, want, (size_t)n * sizeof(*p));
}

int main(void)
{
	struct nx2_range p[8];
	CHECK(same(p, nx2_range_without(10, 90, NULL, 0, p, 8), (struct nx2_range[]){ { 10, 90 } }, 1));
	CHECK(!nx2_range_without(10, 10, NULL, 0, p, 8));
	/* in the middle, over both edges, outside, empty, all of it */
	CHECK(same(p, nx2_range_without(10, 90, (struct nx2_range[]){ { 30, 40 } }, 1, p, 8), (struct nx2_range[]){ { 10, 30 }, { 40, 90 } }, 2));
	CHECK(same(p, nx2_range_without(10, 90, (struct nx2_range[]){ { 80, 200 }, { 0, 20 } }, 2, p, 8), (struct nx2_range[]){ { 20, 80 } }, 1));
	CHECK(same(p, nx2_range_without(10, 90, (struct nx2_range[]){ { 90, 99 }, { 0, 10 }, { 50, 50 } }, 3, p, 8),
		   (struct nx2_range[]){ { 10, 90 } }, 1));
	CHECK(!nx2_range_without(10, 90, (struct nx2_range[]){ { 0, 100 } }, 1, p, 8));
	/* they overlap, one lies in another, and in no order */
	CHECK(same(p, nx2_range_without(0, 100, (struct nx2_range[]){ { 60, 70 }, { 20, 50 }, { 30, 35 }, { 40, 55 } }, 4, p, 8),
		   (struct nx2_range[]){ { 0, 20 }, { 55, 60 }, { 70, 100 } }, 3));
	/* no more than there is room for */
	CHECK(nx2_range_without(0, 100, (struct nx2_range[]){ { 10, 20 }, { 30, 40 } }, 2, p, 2) == 2 && p[1].lo == 20 && p[1].hi == 30);
	/* against a map of single addresses */
	srand(1);
	for (int round = 0; round < 20000; round++) {
		struct nx2_range out[4];
		char is[64], want[64];
		const uint64_t lo = (uint64_t)rand() % 64, hi = (uint64_t)rand() % 64;
		for (int i = 0; i < 4; i++)
			out[i] = (struct nx2_range){ (uint64_t)rand() % 64, (uint64_t)rand() % 64 };
		for (uint64_t a = 0; a < 64; a++) {
			want[a] = a >= lo && a < hi;
			for (int i = 0; i < 4; i++)
				want[a] &= !(a >= out[i].lo && a < out[i].hi);
		}
		memset(is, 0, sizeof(is));
		const int n = nx2_range_without(lo, hi, out, 4, p, 8);
		for (int i = 0; i < n; i++)
			for (uint64_t a = p[i].lo; a < p[i].hi; a++)
				is[a]++;
		CHECK(!memcmp(is, want, sizeof(is)));
	}
	return 0;
}
