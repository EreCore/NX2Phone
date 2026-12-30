/* SPDX-License-Identifier: GPL-2.0-or-later
 * Address-space allocator for the two windows every process shares:
 *   data window   (Horizon alias region: svcMapPhysicalMemory, RW/R/none)
 *   image window  (Horizon code region: RO image mappings, and address
 *                  reservations that may later hold an image; up to two
 *                  more parts elsewhere hold huge reservations only)
 * Free ranges per window in a sorted array; first fit with alignment and an
 * optional "offset below alignment" for ld.so's reservation pattern. */
#include <stdlib.h>
#include <string.h>
#include "va.h"
#include "low.h"
#include "nx2diag.h"
#include "nx2host.h"
#include "../sync/sync.h"

#define MAXR 8192
struct win { uint64_t lo, hi; uint64_t s[MAXR], e[MAXR]; int n; uint64_t used; };
enum { PARTS = 2, WINDOWS = PARTS + NX2H_HUGE_MAX };   /* W[PARTS...]: the image window's parts for huge reservations */
static struct win W[WINDOWS];
static struct nx2_mutex lock;

static void window(struct win *w, uint64_t lo, uint64_t hi)
{
	w->lo = w->s[0] = lo;
	w->hi = w->e[0] = hi;
	w->n = hi > lo;
	w->used = 0;
}

void nx2_va_init(uint64_t data_lo, uint64_t data_hi, uint64_t image_lo, uint64_t image_hi)
{
	nx2_mutex_init(&lock, 0);
	window(&W[NX2_VA_DATA], data_lo, data_hi);
	window(&W[NX2_VA_IMAGE], image_lo, image_hi);
	for (int i = PARTS; i < WINDOWS; i++)
		window(&W[i], nx2h_info()->huge_lo[i - PARTS], nx2h_info()->huge_hi[i - PARTS]);
	(void)nx2p_low_init(0);
}

int nx2_va_window_of(uint64_t addr)
{
	for (int w = 0; w < WINDOWS; w++)
		if (addr >= W[w].lo && addr < W[w].hi)
			return w < PARTS ? w : NX2_VA_IMAGE;
	return -1;
}

/* what holds a: the window or one of its parts */
static struct win *part(int win, uint64_t a)
{
	for (int i = PARTS; win == NX2_VA_IMAGE && i < WINDOWS; i++)
		if (a >= W[i].lo && a < W[i].hi)
			return &W[i];
	return &W[win];
}

static void remove_at(struct win *w, int i)
{
	memmove(&w->s[i], &w->s[i + 1], (size_t)(w->n - i - 1) * sizeof(uint64_t));
	memmove(&w->e[i], &w->e[i + 1], (size_t)(w->n - i - 1) * sizeof(uint64_t));
	w->n--;
}

static int insert_at(struct win *w, int i, uint64_t s, uint64_t e)
{
	if (w->n >= MAXR)
		return -1;
	memmove(&w->s[i + 1], &w->s[i], (size_t)(w->n - i) * sizeof(uint64_t));
	memmove(&w->e[i + 1], &w->e[i], (size_t)(w->n - i) * sizeof(uint64_t));
	w->s[i] = s;
	w->e[i] = e;
	w->n++;
	return 0;
}

/* take [a, a+len) out of free range i */
static int carve(struct win *w, int i, uint64_t a, uint64_t len)
{
	uint64_t s = w->s[i], e = w->e[i];
	if (a == s && a + len == e)
		remove_at(w, i);
	else if (a == s)
		w->s[i] = a + len;
	else if (a + len == e)
		w->e[i] = a;
	else {
		w->e[i] = a;
		if (insert_at(w, i + 1, a + len, e) < 0) {
			w->e[i] = e;
			return -1;
		}
	}
	w->used += len;
	return 0;
}

static uint64_t take(struct win *w, uint64_t len, uint64_t align, uint64_t below)
{
	for (int i = 0; i < w->n; i++) {
		uint64_t a = ((w->s[i] + below + align - 1) & ~(align - 1)) - below;
		if (a < w->s[i])
			a += align;
		if (a + len <= w->e[i] && a + len > a)
			return carve(w, i, a, len) < 0 ? 0 : a;
	}
	return 0;
}

/* The last place in w: what is free stays in one piece in front of it. */
static uint64_t take_last(struct win *w, uint64_t len, uint64_t align, uint64_t below)
{
	for (int i = w->n - 1; i >= 0; i--) {
		if (w->e[i] - w->s[i] < len)
			continue;
		const uint64_t a = ((w->e[i] - len + below) & ~(align - 1)) - below;
		if (a >= w->s[i] && a <= w->e[i] - len)
			return carve(w, i, a, len) < 0 ? 0 : a;
	}
	return 0;
}

/* Does the window have room for a huge reservation and for code? */
static uint64_t beside_code(void)
{
	const struct win *w = &W[NX2_VA_IMAGE];
	const uint64_t left = w->hi - w->lo - w->used;
	return left > NX2_VA_FOR_CODE ? left - NX2_VA_FOR_CODE : 0;
}

uint64_t nx2_va_largest(void)
{
	uint64_t most = 0;
	nx2_mutex_lock(&lock);
	for (int k = 0; k < W[NX2_VA_IMAGE].n; k++)
		if (W[NX2_VA_IMAGE].e[k] - W[NX2_VA_IMAGE].s[k] > most)
			most = W[NX2_VA_IMAGE].e[k] - W[NX2_VA_IMAGE].s[k];
	if (most > beside_code())
		most = beside_code();
	for (int i = PARTS; i < WINDOWS; i++)
		for (int k = 0; k < W[i].n; k++)
			if (W[i].e[k] - W[i].s[k] > most)
				most = W[i].e[k] - W[i].s[k];
	nx2_mutex_unlock(&lock);
	return most;
}

uint64_t nx2_va_alloc(int win, uint64_t len, uint64_t align, uint64_t below)
{
	uint64_t a = 0;
	nx2_mutex_lock(&lock);
	const int image = win == NX2_VA_IMAGE, huge = image && len >= NX2_VA_HUGE;
	for (int i = PARTS; huge && i < WINDOWS && !a; i++)
		a = take(&W[i], len, align, below);
	if (!a && (!huge || beside_code() >= len))
		a = take(&W[win], len, align, below);
	/* The window is full, and who gets no addresses ends: better in the parts, at their end. */
	const int full = image && !huge && !a;
	for (int i = WINDOWS - 1; full && i >= PARTS && !a; i--)
		a = take_last(&W[i], len, align, below);
	nx2_mutex_unlock(&lock);
	static int said;
	if (full && a && !__atomic_exchange_n(&said, 1, __ATOMIC_RELAXED))
		NX2_LOGW(MEM, 3099, "the image window is full, %llu KiB lie in a part for huge ones", (unsigned long long)(len >> 10));
	if (!a && len >= NX2_VA_HUGE)      /* Chromium tries 260 GiB first and is content with less */
		NX2_LOGW(MEM, 3098, "no address range of %llu GiB", (unsigned long long)(len >> 30));
	else if (!a)
		NX2_LOGE(MEM, 3001, "no %s address range of %llu KiB (align %llu)", win ? "image" : "data",
			 (unsigned long long)(len >> 10), (unsigned long long)align);
	return a;
}

void nx2_va_say(void)
{
	uint64_t used = 0, all = 0;
	int parts = 0;
	nx2_mutex_lock(&lock);
	for (int i = PARTS; i < WINDOWS; i++) {
		used += W[i].used;
		all += W[i].hi - W[i].lo;
		parts += W[i].hi > W[i].lo;
	}
	const uint64_t code = W[NX2_VA_IMAGE].used, window = W[NX2_VA_IMAGE].hi - W[NX2_VA_IMAGE].lo;
	nx2_mutex_unlock(&lock);
	NX2_LOGI(MEM, 3104, "once a minute: addresses in use %llu/%llu GiB beside the code, %llu/%llu GiB in %d parts for huge ones (largest piece %llu GiB)",
		 (unsigned long long)(code >> 30), (unsigned long long)(window >> 30), (unsigned long long)(used >> 30),
		 (unsigned long long)(all >> 30), parts, (unsigned long long)(nx2_va_largest() >> 30));
}

/* First free interval whose start is >= a. */
static int lower_bound(const struct win *w, uint64_t a)
{
	int lo = 0, hi = w->n;
	while (lo < hi) {
		int mid = lo + (hi - lo) / 2;
		if (w->s[mid] < a)
			lo = mid + 1;
		else
			hi = mid;
	}
	return lo;
}

uint64_t nx2_va_near(int win, uint64_t a, uint64_t len)
{
	struct win *w = part(win, a);
	uint64_t best = 0, dist = UINT64_MAX;
	int at = -1;
	nx2_mutex_lock(&lock);
	for (int i = 0; i < w->n; i++) {
		if (w->e[i] - w->s[i] < len)
			continue;
		uint64_t last = w->e[i] - len, c = a < w->s[i] ? w->s[i] : a > last ? last : a;
		uint64_t d = c < a ? a - c : c - a;
		if (d < dist) {
			dist = d;
			best = c;
			at = i;
		}
	}
	if (at >= 0 && carve(w, at, best, len) < 0)
		best = 0;
	nx2_mutex_unlock(&lock);
	return best;
}

int nx2_va_claim(int win, uint64_t a, uint64_t len)
{
	struct win *w = part(win, a);
	int rc = -1;
	nx2_mutex_lock(&lock);
	int i = lower_bound(w, a);
	if (i == w->n || w->s[i] != a)
		i--;
	if (i >= 0 && len && a < w->e[i] && len <= w->e[i] - a)
		rc = carve(w, i, a, len);
	nx2_mutex_unlock(&lock);
	return rc;
}

void nx2_va_free(int win, uint64_t a, uint64_t len)
{
	struct win *w = part(win, a);
	nx2_mutex_lock(&lock);
	int i = lower_bound(w, a);
	if (!len || a < w->lo || a >= w->hi || len > w->hi - a ||
	    (i && w->e[i - 1] > a) || (i < w->n && w->s[i] < a + len)) {
		nx2_mutex_unlock(&lock);
		NX2_LOGE(MEM, 3003, "invalid or overlapping VA release %#llx+%llu",
			 (unsigned long long)a, (unsigned long long)len);
		return;
	}
	/* merge with neighbours */
	int merged = 0;
	if (i > 0 && w->e[i - 1] == a) {
		w->e[i - 1] += len;
		merged = 1;
		if (i < w->n && w->s[i] == a + len) {
			w->e[i - 1] = w->e[i];
			remove_at(w, i);
		}
	} else if (i < w->n && w->s[i] == a + len) {
		w->s[i] = a;
		merged = 1;
	}
	if (!merged && insert_at(w, i, a, a + len) < 0)
		NX2_LOGW(MEM, 3002, "address allocator full, %llu KiB lost", (unsigned long long)(len >> 10));
	w->used -= len;
	nx2_mutex_unlock(&lock);
}

void nx2_va_stats(int win, uint64_t *used, int *fragments)
{
	nx2_mutex_lock(&lock);
	*used = W[win].used;
	*fragments = W[win].n;
	for (int i = PARTS; win == NX2_VA_IMAGE && i < WINDOWS; i++) {
		*used += W[i].used;
		*fragments += W[i].n > 1 ? W[i].n - 1 : 0;
	}
	nx2_mutex_unlock(&lock);
}
