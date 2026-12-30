/* SPDX-License-Identifier: GPL-2.0-or-later
 * The searches through code look at sixteen words at once. Here each of them
 * is compared with one that looks at every word: code made of everything that
 * comes close to what is meant, at every offset and with every length.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "elf/rewrite.h"

static uint32_t seed = 4711;
static uint32_t rnd(void) { return seed = seed * 1664525u + 1013904223u; }

static int unsign_slowly(uint32_t *w, uint64_t n)
{
	int found = 0;
	for (uint64_t i = 0; i < n; i++) {
		if (w[i] == 0xd503233fu || w[i] == 0xd503237fu)
			w[i] = 0xd503245fu;
		else if ((w[i] & 0xffffff1fu) == 0xd503231fu || (w[i] & 0xffffff3fu) == 0xd503211fu)
			w[i] = NX2_INSN_NOP;
		else if (w[i] == 0xd65f0bffu || w[i] == 0xd65f0fffu)
			w[i] = 0xd65f03c0u;
		else
			continue;
		found++;
	}
	return found;
}

struct list { int n; struct nx2_site s[4096]; };
static int add(void *ctx, const struct nx2_site *s)
{
	struct list *l = ctx;
	l->s[l->n++] = *s;
	return 0;
}

static int scan_slowly(uint32_t *w, uint64_t n, uint64_t base, struct list *l)
{
	for (uint64_t i = 0; i < n; i++) {
		struct nx2_site s;
		uint32_t word = w[i];
		const int k = nx2_classify(&word, &s);
		if (!k)
			continue;
		s.offset = base + 4 * i;
		if (k == NX2_SITE_INPLACE)
			w[i] = word;
		add(l, &s);
	}
	return l->n;
}

/* what is meant, and what only looks like it */
static const uint32_t words[] = {
	0xd4000001, 0xd4000002, 0xd4200000, 0xd4400000, 0xd4a00001, 0xd69f03e0, 0xd6bf03e0, 0xd69f0bff, 0xd69f0fff, 0xd503205f,
	0xd503207f, 0xd53be040, 0xd53be020, 0xd53be000, 0xd5380000, 0xd5380600, 0xd53bd040, 0xd51bd040, 0xd5184000, 0xd50b7520,
	0xd503233f, 0xd503237f, 0xd503231f, 0xd50323bf, 0xd50323ff, 0xd503239f, 0xd503211f, 0xd503215f, 0xd503219f, 0xd50321df,
	0xd503213f, 0xd503221f, 0xd503241f, 0xd503245f, 0xd503201f, 0xd5033bbf, 0xd65f0bff, 0xd65f0fff, 0xd65f03c0, 0xd63f0200,
	0xd61f0200, 0xd73f0811, 0xd71f0811, 0xd5033fdf, 0xb9000109, 0xf9000109, 0xb900013f, 0xaa1f03e8, 0xd2800008, 0x90000008,
	0xf9400108, 0xd63f0100, 0x94000010, 0xd4207d00, 0x14000000, 0xb4000048, 0x39000109, 0xb9000509, 0xd5ffffff, 0xd4ffffff,
};
enum { N = 4096 };

int main(void)
{
	static uint32_t a[N], b[N], from[N];
	static struct list la, lb;
	int all = 0;
	for (int round = 0; round < 6000; round++) {
		const uint64_t at = rnd() >> 20 & 31, n = round % 3 ? rnd() >> 16 & 255 : rnd() >> 16 & 2047;
		for (uint64_t i = 0; i < at + n + 8; i++) {
			const uint32_t r = rnd() >> 8;
			from[i] = r & 3 ? words[(r >> 2) % (sizeof(words) / sizeof(*words))] : rnd() ^ rnd() >> 16;
			if (!(r & 0x7000))   /* one wrong bit */
				from[i] ^= 1u << (r >> 16 & 31);
		}
		memcpy(a, from, sizeof(a));
		memcpy(b, from, sizeof(b));
		const int ua = nx2_unsign((uint8_t *)(a + at), 4 * n + (rnd() >> 30)), ub = unsign_slowly(b + at, n);
		if (ua != ub || memcmp(a, b, sizeof(a))) {
			printf("round %d: nx2_unsign found %d places instead of %d\n", round, ua, ub);
			return 1;
		}
		memcpy(a, from, sizeof(a));
		memcpy(b, from, sizeof(b));
		la.n = lb.n = 0;
		memset(&la, 0, sizeof(la));
		memset(&lb, 0, sizeof(lb));
		const int sa = nx2_scan((uint8_t *)(a + at), 4 * n + (rnd() >> 30), 64, add, &la, NULL), sb = scan_slowly(b + at, n, 64, &lb);
		if (sa != sb || la.n != lb.n || memcmp(a, b, sizeof(a))) {
			printf("round %d: nx2_scan found %d places instead of %d\n", round, sa, sb);
			return 1;
		}
		for (int i = 0; i < la.n; i++)
			if (la.s[i].offset != lb.s[i].offset || la.s[i].insn != lb.s[i].insn || la.s[i].kind != lb.s[i].kind || la.s[i].value != lb.s[i].value) {
				printf("round %d: place %d differs\n", round, i);
				return 1;
			}
		/* a store to address 0 before abort(): word by word is what a block of fifteen or less gets */
		memcpy(a, from, sizeof(a));
		const int qa = nx2_quiet_crashes((uint8_t *)(a + at), 4 * n);
		int qb = 0;
		memcpy(b, from, sizeof(b));
		for (uint64_t i = 1; i + 3 < n; i++) {
			const uint64_t lo = i > 7 ? i - 7 : 0;   /* it looks back seven words at most, and three ahead */
			uint32_t part[12];
			const uint64_t m = i + 4 - lo;
			memcpy(part, b + at + lo, 4 * m);        /* with what was changed before it */
			for (uint64_t k = 1; k + 3 < m; k++)     /* only the one in question may be a store */
				if (lo + k != i && (part[k] & 0xbffffc00u) == 0xb9000000u)
					part[k] ^= 0x400u;
			if (nx2_quiet_crashes((uint8_t *)part, 4 * m) == 1) {
				b[at + i] = NX2_INSN_NOP;
				qb++;
			}
		}
		if (qa != qb || memcmp(a, b, sizeof(a))) {
			printf("round %d: nx2_quiet_crashes found %d places instead of %d\n", round, qa, qb);
			return 1;
		}
		all += ua + sa + qa;
	}
	printf("OK, %d places\n", all);
	return all < 10000;
}
