/* SPDX-License-Identifier: GPL-2.0-or-later
 * Ranges of addresses: what is left of one when others are taken out of it.
 * Project maintainer: EreCore (Dean Schroeder) */
#ifndef NX2_RANGES_H
#define NX2_RANGES_H
#include <stddef.h>
#include <stdint.h>

struct nx2_range { uint64_t lo, hi; };

/* [lo, hi) without the n ranges of out, which may be empty, overlap and come in any order: at most max pieces, by their
 * addresses. Returns how many. */
static inline int nx2_range_without(uint64_t lo, uint64_t hi, const struct nx2_range *out, int n, struct nx2_range *piece, int max)
{
	int k = 0;
	while (lo < hi && k < max) {
		const struct nx2_range *next = NULL;
		for (int i = 0; i < n; i++)
			if (out[i].lo < out[i].hi && out[i].hi > lo && out[i].lo < hi && (!next || out[i].lo < next->lo))
				next = &out[i];
		const uint64_t end = next ? next->lo : hi;
		if (end > lo)
			piece[k++] = (struct nx2_range){ lo, end };
		lo = next ? next->hi : hi;
	}
	return k;
}

/* Divides what is free (gap, n of them, which it sorts and changes): one piece of up to *image bytes for code, and nearly
 * all the rest in at most most pieces for huge reservations, none smaller than least. The short ones come first, so that
 * small wishes leave the long ones whole. Together keep bytes stay with nobody, for whoever looks for addresses at
 * random. Everything begins at a multiple of 2 MiB. Returns how many pieces; *image is 0 when there is no room at all. */
static inline int nx2_ranges_divide(struct nx2_range *gap, int n, uint64_t *image, uint64_t keep, uint64_t least,
				    struct nx2_range *code, struct nx2_range *huge, int most)
{
	const uint64_t two = 2ULL << 20;
	int k = 0;
	for (int i = 0; i < n; i++) {
		gap[i].lo = (gap[i].lo + two - 1) & ~(two - 1);
		gap[i].hi &= ~(two - 1);
		if (gap[i].hi > gap[i].lo)
			gap[k++] = gap[i];
	}
	n = k;
#define NX2_LEN(r) ((r).hi - (r).lo)
#define NX2_SORT() \
	for (int i = 1; i < n; i++) \
		for (int j = i; j > 0 && NX2_LEN(gap[j]) < NX2_LEN(gap[j - 1]); j--) { \
			const struct nx2_range t = gap[j]; \
			gap[j] = gap[j - 1]; \
			gap[j - 1] = t; \
		}
	NX2_SORT();
	/* the code goes into the shortest one that holds it */
	int at = 0;
	for (; *image >= least / 8 && *image; *image /= 2) {
		for (at = 0; at < n && NX2_LEN(gap[at]) < *image; at++)
			;
		if (at < n)
			break;
	}
	if (!n || at == n || *image < least / 8) {
		*image = 0;
		return 0;
	}
	*code = (struct nx2_range){ gap[at].lo, gap[at].lo + *image };
	gap[at].lo += *image;
	NX2_SORT();
	/* what is too short for a part stays, and if that is not enough, the end of the longest */
	int from = 0;
	uint64_t left = 0;
	for (; from < n && (NX2_LEN(gap[from]) < least || n - from > most); from++)
		left += NX2_LEN(gap[from]);
	if (from < n && left < keep && NX2_LEN(gap[n - 1]) > keep - left + least)
		gap[n - 1].hi -= (keep - left + two - 1) & ~(two - 1);
	NX2_SORT();
	for (k = 0; from + k < n && k < most; k++)
		huge[k] = gap[from + k];
#undef NX2_SORT
#undef NX2_LEN
	return k;
}
#endif
