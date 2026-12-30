/* SPDX-License-Identifier: GPL-2.0-or-later
 * Names of address ranges (labels.h): a sorted array per process.
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * Without memory for an entry the range just has no name: nothing but the
 * text of /proc/self/maps depends on it.
 */
#include <stdlib.h>
#include <string.h>
#include "labels.h"

static void put(struct nx2_label *l)
{
	if (!--l->refs)
		free(l);
}

static struct nx2_label *make(int file, uint64_t dev, uint64_t ino, const char *text)
{
	size_t n = strlen(text) + 1;
	struct nx2_label *l = malloc(sizeof(*l) + n);
	if (l) {
		*l = (struct nx2_label){ .file = file, .dev = dev, .ino = ino };
		memcpy(l->text, text, n);
	}
	return l;
}

/* the first span that ends behind a */
static int first_behind(const struct nx2_labels *t, uint64_t a)
{
	int lo = 0, hi = t->n;
	while (lo < hi) {
		int mid = lo + (hi - lo) / 2;
		if (t->v[mid].end <= a)
			lo = mid + 1;
		else
			hi = mid;
	}
	return lo;
}

static int room(struct nx2_labels *t, int more)
{
	if (t->n + more <= t->cap)
		return 0;
	int cap = t->cap ? t->cap * 2 : 64;
	while (cap < t->n + more)
		cap *= 2;
	struct nx2_span *v = realloc(t->v, (size_t)cap * sizeof(*v));
	if (!v)
		return -1;
	t->v = v;
	t->cap = cap;
	return 0;
}

static void open_at(struct nx2_labels *t, int i)
{
	memmove(&t->v[i + 1], &t->v[i], (size_t)(t->n - i) * sizeof(t->v[0]));
	t->n++;
}

static void close_at(struct nx2_labels *t, int i, int count)
{
	memmove(&t->v[i], &t->v[i + count], (size_t)(t->n - i - count) * sizeof(t->v[0]));
	t->n -= count;
}

void nx2_labels_cut(struct nx2_labels *t, uint64_t lo, uint64_t hi)
{
	int i = first_behind(t, lo);
	if (i == t->n || t->v[i].start >= hi)
		return;
	struct nx2_span *s = &t->v[i];
	if (s->start < lo) {
		if (s->end > hi) {   /* out of the middle */
			if (room(t, 1)) {
				put(s->l);
				close_at(t, i, 1);
				return;
			}
			open_at(t, i);
			s = &t->v[i];
			s->l->refs++;
			s[1].off += hi - s[1].start;
			s[1].start = hi;
			s->end = lo;
			return;
		}
		s->end = lo;
		i++;
	}
	int from = i;
	for (; i < t->n && t->v[i].end <= hi; i++)
		put(t->v[i].l);
	if (i < t->n && t->v[i].start < hi) {
		t->v[i].off += hi - t->v[i].start;
		t->v[i].start = hi;
	}
	close_at(t, from, i - from);
}

static int goes_on(const struct nx2_span *a, const struct nx2_span *b)
{
	const struct nx2_label *l = a->l, *m = b->l;
	if (a->end != b->start || l->file != m->file)
		return 0;
	return l->file ? l->dev == m->dev && l->ino == m->ino && a->off + (a->end - a->start) == b->off && !strcmp(l->text, m->text) :
			 !strcmp(l->text, m->text);
}

/* takes the reference to l; [lo, hi) is free */
static void add(struct nx2_labels *t, uint64_t lo, uint64_t hi, uint64_t off, struct nx2_label *l)
{
	if (room(t, 1)) {
		put(l);
		return;
	}
	int i = first_behind(t, lo);
	open_at(t, i);
	t->v[i] = (struct nx2_span){ lo, hi, off, l };
	if (i + 1 < t->n && goes_on(&t->v[i], &t->v[i + 1])) {
		t->v[i].end = t->v[i + 1].end;
		put(t->v[i + 1].l);
		close_at(t, i + 1, 1);
	}
	if (i && goes_on(&t->v[i - 1], &t->v[i])) {
		t->v[i - 1].end = t->v[i].end;
		put(t->v[i].l);
		close_at(t, i, 1);
	}
}

void nx2_labels_file(struct nx2_labels *t, uint64_t lo, uint64_t hi, uint64_t off, uint64_t dev, uint64_t ino, const char *path)
{
	nx2_labels_cut(t, lo, hi);
	/* the segments of a library follow each other: one text for all */
	int i = first_behind(t, lo);
	struct nx2_label *l = i ? t->v[i - 1].l : NULL;
	if (l && l->file && l->dev == dev && l->ino == ino && !strcmp(l->text, path))
		l->refs++;
	else if (!(l = make(1, dev, ino, path)))
		return;
	else
		l->refs = 1;
	add(t, lo, hi, off, l);
}

void nx2_labels_clear(struct nx2_labels *t)
{
	for (int i = 0; i < t->n; i++)
		put(t->v[i].l);
	free(t->v);
	*t = (struct nx2_labels){ 0 };
}
