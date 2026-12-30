/* SPDX-License-Identifier: GPL-2.0-or-later
 * One block for an image out of several pieces of memory.
 *
 * The loader wants the memory of a library in one piece: 163 MiB for Chromium,
 * 154 for Firefox, 208 for the compiled code of a large game. After some minutes
 * there is none. In run 0051 897 MiB were free and the longest piece had 149, and
 * games and web pages ended for that, 59 times in nine minutes.
 *
 * The system can show pieces next to each other at addresses of their own (on the
 * console svcMapMemory, as for the stack of each thread). There the loader fills
 * them as if they were one. To be mapped as code each goes its own way, to
 * addresses that follow one another: it needs only as many entries of the
 * console's loader as it has pieces.
 *
 * Whoever holds the address of such a block (its window) uses it like any other.
 * A block is either shown or mapped. Not locked, but for the list: one block is
 * only ever used by the thread that loads or frees the image.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#ifndef NX2_JOINED_H
#define NX2_JOINED_H
#include <stdint.h>
#include <stdlib.h>
#include "nx2host.h"

#define NX2_JOIN_MOST 96                /* pieces of one block */
/* From which size on, and the smallest piece (but for the last one). For code: each piece takes a place of the console's
 * loader. A program that began got no 12 MiB for one library, with 239 MiB free, and ended (run 0063). For ordinary
 * memory: when a game ended in run 0052, 298 MiB were free, and no piece had more than one. */
#define NX2_JOIN_CODE (2ULL << 20)
#define NX2_JOIN_CODE_PIECE (1ULL << 20)
#define NX2_JOIN_DATA (256ULL << 10)
#define NX2_JOIN_DATA_PIECE (64ULL << 10)

struct nx2_joined {
	uint64_t at, len;               /* the window; at 0: it was given back, and whoever has the block calls it by its own address */
	int n, shown;
	struct { uint64_t a, len; } p[NX2_JOIN_MOST];
	void *tag;                      /* the host's, for the window */
	struct nx2_joined *next;
};

/* What a host does for it. All return 0 or an NX2H_ error, but for the first three. */
struct nx2_join_host {
	uint64_t (*take)(uint64_t most, uint64_t least, uint64_t *len);   /* a piece, as long as there is one; 0: none */
	void (*give)(uint64_t a, uint64_t len);
	uint64_t (*window)(uint64_t len, void **tag);                     /* addresses; 0: none */
	void (*window_gone)(uint64_t at, uint64_t len, void *tag);
	int (*show)(uint64_t at, uint64_t a, uint64_t len);
	int (*hide)(uint64_t at, uint64_t a, uint64_t len);
	int (*map)(uint64_t dst, uint64_t a, uint64_t len, const struct nx2h_range *r, int count);
	int (*unmap)(uint64_t dst, uint64_t a, uint64_t len);
};

static inline int nx2_join_hide(const struct nx2_join_host *h, struct nx2_joined *j)
{
	uint64_t off = j->len;
	for (int i = j->n - 1; i >= 0; i--) {
		off -= j->p[i].len;
		const int rc = h->hide(j->at + off, j->p[i].a, j->p[i].len);
		if (rc)
			return rc;
	}
	j->shown = 0;
	return 0;
}

static inline int nx2_join_show(const struct nx2_join_host *h, struct nx2_joined *j)
{
	uint64_t off = 0;
	for (int i = 0; i < j->n; off += j->p[i++].len) {
		const int rc = h->show(j->at + off, j->p[i].a, j->p[i].len);
		if (rc) {
			while (i-- > 0) {
				off -= j->p[i].len;
				(void)h->hide(j->at + off, j->p[i].a, j->p[i].len);
			}
			return rc;
		}
	}
	j->shown = 1;
	return 0;
}

/* Gives back what it is made of. Nobody uses it any more. */
static inline void nx2_join_free(const struct nx2_join_host *h, struct nx2_joined *j)
{
	/* A piece that cannot be taken out of the window stays where it is: nobody else may get it. */
	if (j->shown && nx2_join_hide(h, j))
		return;
	if (j->at)
		h->window_gone(j->at, j->len, j->tag);
	for (int i = 0; i < j->n; i++)
		h->give(j->p[i].a, j->p[i].len);
	free(j);
}

/* len bytes, shown and to be written to, or NULL */
static inline struct nx2_joined *nx2_join_make(const struct nx2_join_host *h, uint64_t len, uint64_t piece)
{
	struct nx2_joined *j = calloc(1, sizeof(*j));
	if (!j)
		return NULL;
	uint64_t left = len;
	while (left && j->n < NX2_JOIN_MOST) {
		uint64_t got = 0;
		const uint64_t a = h->take(left, left < piece ? left : piece, &got);
		if (!a)
			break;
		j->p[j->n].a = a;
		j->p[j->n++].len = got;
		left -= got;
	}
	j->len = len - left;
	if (!left) {
		j->at = h->window(len, &j->tag);
		if (j->at && !nx2_join_show(h, j))
			return j;
	}
	nx2_join_free(h, j);
	return NULL;
}

/* The part of the ranges that lies in [off, off + len), counted from there */
static inline int nx2_join_ranges(const struct nx2h_range *r, int count, uint64_t off, uint64_t len, struct nx2h_range *out)
{
	int n = 0;
	for (int i = 0; i < count; i++) {
		const uint64_t lo = r[i].offset > off ? r[i].offset : off, end = r[i].offset + r[i].size;
		const uint64_t hi = end < off + len ? end : off + len;
		if (lo >= hi)
			continue;
		out[n] = r[i];
		out[n].offset = lo - off;
		out[n++].size = hi - lo;
	}
	return n;
}

/* As nx2h_image_map: on success the block is no longer to be seen, else it is as before. */
static inline int nx2_join_map(const struct nx2_join_host *h, struct nx2_joined *j, uint64_t dst, const struct nx2h_range *r, int count)
{
	struct nx2h_range part[32];
	uint64_t off = 0;
	int rc, i;
	if (!j->shown || count > 32 || (rc = nx2_join_hide(h, j)))
		return NX2H_EINVAL;
	for (i = 0; i < j->n; off += j->p[i++].len) {
		int n = nx2_join_ranges(r, count, off, j->p[i].len, part);
		if (!n)       /* it lies between two parts of the library. Nobody looks there, but the console wants to be told */
			part[n++] = (struct nx2h_range){ 0, j->p[i].len, NX2H_PROT_R };
		if ((rc = h->map(dst + off, j->p[i].a, j->p[i].len, part, n)))
			break;
	}
	if (i == j->n)
		return 0;
	while (i-- > 0) {
		off -= j->p[i].len;
		if (h->unmap(dst + off, j->p[i].a, j->p[i].len))
			return NX2H_EINVAL;
	}
	return nx2_join_show(h, j) ? NX2H_EINVAL : rc;
}

static inline int nx2_join_unmap(const struct nx2_join_host *h, struct nx2_joined *j, uint64_t dst)
{
	uint64_t off = 0;
	for (int i = 0; i < j->n; off += j->p[i++].len) {
		const int rc = h->unmap(dst + off, j->p[i].a, j->p[i].len);
		if (rc)
			return rc;
	}
	return j->at ? nx2_join_show(h, j) : 0;
}

/* The image is mapped and needs its window no longer, which others need: there are only 2 GiB of such addresses on the
 * console, and every thread takes some for its stack. Held until the program ended, they ran out, and no thread began
 * any more (run 0065). Returns the block's new name, or NULL when it keeps the old one. Under the lock of the list. */
static inline struct nx2_joined *nx2_join_settle(struct nx2_joined *j, uint64_t *at, void **tag)
{
	if (!j || j->shown || !j->at)
		return NULL;
	*at = j->at;
	*tag = j->tag;
	j->at = 0;
	return j;
}

/* ---- the list of them ---- */
static inline struct nx2_joined *nx2_join_find(struct nx2_joined *list, const void *at)
{
	while (list && (list->at ? list->at != (uint64_t)(uintptr_t)at : (const void *)list != at))
		list = list->next;
	return list;
}

static inline void nx2_join_unlink(struct nx2_joined **list, const struct nx2_joined *j)
{
	while (*list && *list != j)
		list = &(*list)->next;
	if (*list)
		*list = j->next;
}
#endif
