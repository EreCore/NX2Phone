/* SPDX-License-Identifier: GPL-2.0-or-later
 * The blocks of memory the guest has, by address.
 *
 * A phone has several thousand of them. They used to be in a plain list that
 * was searched from the start for each block given back, under the lock every
 * program needs for memory. This is a hash table (open addressing, no marks
 * for removed entries), so it takes as long with 30,000 blocks as with 30.
 *
 * Not locked: the caller does that.
 */
#ifndef NX2_BLOCKS_H
#define NX2_BLOCKS_H
#include <stdint.h>

#define NX2_BLOCKS_SLOTS 65536                  /* a power of two */
#define NX2_BLOCKS_MAX (NX2_BLOCKS_SLOTS / 2)

struct nx2_blocks {
	int n;
	struct { uint64_t addr, len; } s[NX2_BLOCKS_SLOTS];   /* addr 0: free */
};

static inline uint32_t nx2_blocks_home(uint64_t addr)
{
	return (uint32_t)(((addr >> 12) * 0x9E3779B97F4A7C15ULL) >> 48) & (NX2_BLOCKS_SLOTS - 1);
}

/* the slot of the block that starts at addr, or -1 */
static inline int nx2_blocks_find(const struct nx2_blocks *b, uint64_t addr)
{
	for (uint32_t i = nx2_blocks_home(addr); addr && b->s[i].addr; i = (i + 1) & (NX2_BLOCKS_SLOTS - 1))
		if (b->s[i].addr == addr)
			return (int)i;
	return -1;
}

/* 0, or -1 when the table is full or has a block there already */
static inline int nx2_blocks_add(struct nx2_blocks *b, uint64_t addr, uint64_t len)
{
	uint32_t i = nx2_blocks_home(addr);
	if (!addr || b->n >= NX2_BLOCKS_MAX)
		return -1;
	for (; b->s[i].addr; i = (i + 1) & (NX2_BLOCKS_SLOTS - 1))
		if (b->s[i].addr == addr)
			return -1;
	b->s[i].addr = addr;
	b->s[i].len = len;
	b->n++;
	return 0;
}

/* Empties the slot. What follows it moves up unless it is where it belongs,
 * or nobody would find it any more. */
static inline void nx2_blocks_remove(struct nx2_blocks *b, int slot)
{
	uint32_t i = (uint32_t)slot, j = i;
	for (;;) {
		j = (j + 1) & (NX2_BLOCKS_SLOTS - 1);
		if (!b->s[j].addr)
			break;
		uint32_t from_home = (j - nx2_blocks_home(b->s[j].addr)) & (NX2_BLOCKS_SLOTS - 1);
		if (from_home >= ((j - i) & (NX2_BLOCKS_SLOTS - 1))) {
			b->s[i] = b->s[j];
			i = j;
		}
	}
	b->s[i].addr = b->s[i].len = 0;
	b->n--;
}
#endif
