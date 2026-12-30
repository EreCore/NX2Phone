/* SPDX-License-Identifier: GPL-2.0-or-later
 * Shared low-4GiB address window and lazy-commit backing for 32-bit guest heaps (WP23).
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include "low.h"

#include <stdlib.h>
#include <string.h>

#include "nx2diag.h"
#include "nx2host.h"
#include "../sync/sync.h"

#define PAGE 4096ULL
#define UP(x, a) (((x) + (a) - 1) & ~((uint64_t)(a) - 1))
#define DOWN(x, a) ((x) & ~((uint64_t)(a) - 1))

/* Small incremental commits (LOS 48 KiB, RosAlloc MoreCore) use 256 KiB chunks
 * to stay well within RO's 4096 mapping limit; large contiguous commits cap at
 * 4 MiB so that fragmented extents still fit and memory comes back piece by piece. */
#define LOW_GRAIN (256ULL << 10)
#define LOW_CHUNK_MAX (4ULL << 20)   /* larger ones only while the host has as much in one piece */
#define LOW_STEP_MAX (2ULL << 20)    /* what a growing heap gets at once */
#define MAX_LOW_FREE 4096

struct low_resv {
	uint64_t start, end;
	int pid;
};

struct low_chunk {
	uint64_t start, end;
	void *stage;
	uint8_t *live;           /* 1 bit per 4 KiB page: logically committed */
	uint32_t nlive;
	struct low_chunk *next;
};

static struct nx2_mutex low_lock;
static int low_inited;
static struct nx2h_low_piece host_pieces[NX2H_LOW_MAX];
static int host_npieces;
static uint64_t total_space;
static uint64_t committed_bytes;

/* Sorted non-overlapping free VA intervals within host_pieces[]. */
static uint64_t free_s[MAX_LOW_FREE], free_e[MAX_LOW_FREE];
static int free_n;

/* Sorted non-overlapping active reservations with owning pid. */
static struct low_resv *resvs;
static int resv_n, resv_cap;

/* Sorted non-overlapping committed RO image mappings. */
static struct low_chunk *chunks;

static int bit_get(const uint8_t *m, size_t i) { return (m[i >> 3] >> (i & 7)) & 1; }

static uint32_t bits_put(uint8_t *m, size_t i, size_t end, int on)
{
	uint32_t n = 0;
	while (i < end) {
		if (!(i & 7) && end - i >= 8) {
			n += (uint32_t)__builtin_popcount(on ? (uint8_t)~m[i >> 3] : m[i >> 3]);
			m[i >> 3] = on ? 0xff : 0;
			i += 8;
			continue;
		}
		if (bit_get(m, i) != on) {
			m[i >> 3] ^= (uint8_t)(1u << (i & 7));
			n++;
		}
		i++;
	}
	return n;
}

static size_t bits_run(const uint8_t *m, size_t i, size_t end)
{
	int on = bit_get(m, i);
	for (i++; i < end;) {
		if (!(i & 7) && end - i >= 8 && m[i >> 3] == (on ? 0xff : 0))
			i += 8;
		else if (bit_get(m, i) == on)
			i++;
		else
			break;
	}
	return i;
}

static int in_host_pieces(uint64_t addr, uint64_t len)
{
	if (!len || addr > NX2P_LOW_END || len > NX2P_LOW_END - addr)
		return 0;
	for (int i = 0; i < host_npieces; i++)
		if (addr >= host_pieces[i].lo && len <= host_pieces[i].hi - host_pieces[i].lo &&
		    addr - host_pieces[i].lo <= host_pieces[i].hi - host_pieces[i].lo - len)
			return 1;
	return 0;
}

/* ---- free-list operations (low_lock held) ---- */
static int free_lower(uint64_t a)
{
	int lo = 0, hi = free_n;
	while (lo < hi) {
		int mid = lo + (hi - lo) / 2;
		if (free_s[mid] < a)
			lo = mid + 1;
		else
			hi = mid;
	}
	return lo;
}

static void free_remove_at(int i)
{
	memmove(&free_s[i], &free_s[i + 1], (size_t)(free_n - i - 1) * sizeof(uint64_t));
	memmove(&free_e[i], &free_e[i + 1], (size_t)(free_n - i - 1) * sizeof(uint64_t));
	free_n--;
}

static int free_insert_at(int i, uint64_t s, uint64_t e)
{
	if (free_n >= MAX_LOW_FREE)
		return -1;
	memmove(&free_s[i + 1], &free_s[i], (size_t)(free_n - i) * sizeof(uint64_t));
	memmove(&free_e[i + 1], &free_e[i], (size_t)(free_n - i) * sizeof(uint64_t));
	free_s[i] = s;
	free_e[i] = e;
	free_n++;
	return 0;
}

static int free_carve(int i, uint64_t a, uint64_t len)
{
	uint64_t s = free_s[i], e = free_e[i];
	if (a == s && a + len == e) {
		free_remove_at(i);
	} else if (a == s) {
		free_s[i] = a + len;
	} else if (a + len == e) {
		free_e[i] = a;
	} else {
		free_e[i] = a;
		if (free_insert_at(i + 1, a + len, e) < 0) {
			free_e[i] = e;
			return -1;
		}
	}
	return 0;
}

static void free_put(uint64_t a, uint64_t len)
{
	if (!len)
		return;
	int i = free_lower(a);
	if ((i > 0 && free_e[i - 1] > a) || (i < free_n && free_s[i] < a + len)) {
		NX2_LOGE(MEM, 3085, "low-4GiB overlapping VA release %#llx+%#llx",
			 (unsigned long long)a, (unsigned long long)len);
		return;
	}
	int merged = 0;
	if (i > 0 && free_e[i - 1] == a && in_host_pieces(free_s[i - 1], (a + len) - free_s[i - 1])) {
		free_e[i - 1] += len;
		merged = 1;
		if (i < free_n && free_s[i] == a + len &&
		    in_host_pieces(free_s[i - 1], free_e[i] - free_s[i - 1])) {
			free_e[i - 1] = free_e[i];
			free_remove_at(i);
		}
	} else if (i < free_n && free_s[i] == a + len &&
		   in_host_pieces(a, free_e[i] - a)) {
		free_s[i] = a;
		merged = 1;
	}
	if (!merged && free_insert_at(i, a, a + len) < 0)
		NX2_LOGW(MEM, 3086, "low-4GiB free list full, %llu KiB lost", (unsigned long long)(len >> 10));
}

static int free_claim_exact(uint64_t a, uint64_t len)
{
	if (!in_host_pieces(a, len))
		return -1;
	int i = free_lower(a);
	if (i == free_n || free_s[i] != a)
		i--;
	if (i >= 0 && a >= free_s[i] && a < free_e[i] && len <= free_e[i] - a)
		return free_carve(i, a, len);
	return -1;
}

static uint64_t free_largest_locked(void)
{
	uint64_t big = 0;
	for (int i = 0; i < free_n; i++)
		if (free_e[i] - free_s[i] > big)
			big = free_e[i] - free_s[i];
	return big;
}

/* ---- reservation tracking (low_lock held) ---- */
static int resv_lower(uint64_t a)
{
	int lo = 0, hi = resv_n;
	while (lo < hi) {
		int mid = lo + (hi - lo) / 2;
		if (resvs[mid].end <= a)
			lo = mid + 1;
		else
			hi = mid;
	}
	return lo;
}

static int resv_grow(int need)
{
	if (resv_n + need <= resv_cap)
		return 0;
	int cap = resv_cap ? resv_cap * 2 : 64;
	while (cap < resv_n + need)
		cap *= 2;
	struct low_resv *nv = realloc(resvs, (size_t)cap * sizeof(*nv));
	if (!nv)
		return -1;
	resvs = nv;
	resv_cap = cap;
	return 0;
}

static int resv_add(uint64_t s, uint64_t e, int pid)
{
	if (resv_grow(1))
		return -1;
	int i = resv_lower(s);
	memmove(&resvs[i + 1], &resvs[i], (size_t)(resv_n - i) * sizeof(*resvs));
	resvs[i] = (struct low_resv){ s, e, pid };
	resv_n++;
	return 0;
}

/* Returns 1 if [addr, addr + len) is completely covered by active reservations,
 * and sets *encl_lo / *encl_hi to the contiguous reserved span around addr. */
static int resv_covered(uint64_t addr, uint64_t len, uint64_t *encl_lo, uint64_t *encl_hi)
{
	uint64_t end = addr + len;
	int i = resv_lower(addr);
	if (i >= resv_n || resvs[i].start > addr)
		return 0;
	uint64_t lo = resvs[i].start, hi = resvs[i].end;
	int pid = resvs[i].pid;
	while (i > 0 && resvs[i - 1].end == lo && resvs[i - 1].pid == pid) {
		i--;
		lo = resvs[i].start;
	}
	int j = resv_lower(addr);
	while (j + 1 < resv_n && resvs[j + 1].start == hi && resvs[j + 1].pid == pid) {
		j++;
		hi = resvs[j].end;
	}
	if (hi < end)
		return 0;
	if (encl_lo)
		*encl_lo = lo;
	if (encl_hi)
		*encl_hi = hi;
	return 1;
}

/* ---- host RO image-map helpers (low_lock held) ---- */
static int map_rw_stage(uint64_t dst, void **stage, uint64_t len)
{
	struct nx2h_range r = { 0, len, NX2H_PROT_R | NX2H_PROT_W };
	int rc = nx2h_image_map(dst, *stage, len, &r, 1);
	if (rc == NX2H_EAGAIN) {
		void *other = nx2h_stage_alloc(len);
		if (other) {
			memcpy(other, *stage, len);
			rc = nx2h_image_map(dst, other, len, &r, 1);
			nx2h_stage_free(rc ? other : *stage, len);
			if (!rc)
				*stage = other;
		}
	}
	return rc == NX2H_EAGAIN ? NX2H_ENOMEM : rc;
}

static struct low_chunk *chunk_make(uint64_t start, uint64_t len, uint64_t live_lo, uint64_t live_hi,
				    int *err_out)
{
	size_t np = (size_t)(len / PAGE);
	size_t map_bytes = (np + 7) / 8;
	uint8_t *live = calloc(1, map_bytes ? map_bytes : 1);
	void *st = live ? nx2h_stage_alloc(len) : NULL;
	struct low_chunk *c = st ? calloc(1, sizeof(*c)) : NULL;
	if (!c) {
		if (st)
			nx2h_stage_free(st, len);
		free(live);
		if (err_out)
			*err_out = NX2H_ENOMEM;
		return NULL;
	}
	memset(st, 0, len);
	int rc = map_rw_stage(start, &st, len);
	if (rc) {
		nx2h_stage_free(st, len);
		free(live);
		free(c);
		if (err_out)
			*err_out = rc;
		return NULL;
	}
	c->start = start;
	c->end = start + len;
	c->stage = st;
	c->live = live;
	if (live_hi > live_lo)
		c->nlive = bits_put(c->live, (size_t)((live_lo - start) / PAGE),
				    (size_t)((live_hi - start) / PAGE), 1);
	committed_bytes += len;
	if (err_out)
		*err_out = 0;
	return c;
}

static void chunk_link(struct low_chunk *c)
{
	struct low_chunk **pp = &chunks;
	while (*pp && (*pp)->start < c->start)
		pp = &(*pp)->next;
	c->next = *pp;
	*pp = c;
}

static int chunk_unmap_free(struct low_chunk **pp)
{
	struct low_chunk *c = *pp;
	uint64_t len = c->end - c->start;
	int rc = nx2h_image_unmap(c->start, c->stage, len);
	if (rc) {
		NX2_LOGE(MEM, 3087, "low-4GiB unmap %#llx+%#llx failed: %s",
			 (unsigned long long)c->start, (unsigned long long)len, nx2h_strerror(rc));
		return rc;
	}
	nx2h_stage_free(c->stage, len);
	committed_bytes -= len;
	*pp = c->next;
	free(c->live);
	free(c);
	return 0;
}

static void init_locked(void)
{
	if (low_inited)
		return;
	low_inited = 1;
	int n = 0;
	if (nx2h_low_init(host_pieces, NX2H_LOW_MAX, &n))
		n = 0;
	host_npieces = n;
	free_n = 0;
	total_space = 0;
	for (int i = 0; i < host_npieces; i++) {
		uint64_t lo = UP(host_pieces[i].lo, PAGE);
		uint64_t hi = DOWN(host_pieces[i].hi, PAGE);
		if (hi > NX2P_LOW_END)
			hi = NX2P_LOW_END;
		if (hi <= lo)
			continue;
		host_pieces[i].lo = lo;
		host_pieces[i].hi = hi;
		free_s[free_n] = lo;
		free_e[free_n] = hi;
		free_n++;
		total_space += hi - lo;
	}
}

int nx2p_low_init(uint64_t min)
{
	nx2_mutex_lock(&low_lock);
	init_locked();
	uint64_t avail = total_space;
	nx2_mutex_unlock(&low_lock);
	if (avail < min) {
		NX2_LOGW(MEM, 3089, "low-4GiB window too small: %llu MiB available, need %llu MiB",
			 (unsigned long long)(avail >> 20), (unsigned long long)(min >> 20));
		return NX2H_ENOSPACE;
	}
	return 0;
}

void nx2p_low_info(struct nx2p_low_info *i)
{
	if (!i)
		return;
	nx2_mutex_lock(&low_lock);
	init_locked();
	i->reserved = total_space;
	i->largest = free_largest_locked();
	i->heaps = 0;
	for (int k = 0; k < free_n; k++)
		i->heaps += (unsigned)((free_e[k] - free_s[k]) / NX2P_LOW_HEAP);
	i->committed = committed_bytes;
	i->pieces = host_npieces;
	nx2_mutex_unlock(&low_lock);
}

int nx2p_low_has(uint64_t addr, uint64_t len)
{
	nx2_mutex_lock(&low_lock);
	init_locked();
	int ok = in_host_pieces(addr, len);
	nx2_mutex_unlock(&low_lock);
	return ok;
}

uint64_t nx2p_low_reserve(uint64_t want, uint64_t len, uint64_t align, int pid)
{
	if (!len || (len & (PAGE - 1)) || len >= NX2P_LOW_END)
		return 0;
	if (align < PAGE)
		align = PAGE;
	if (align & (align - 1))
		return 0;
	nx2_mutex_lock(&low_lock);
	init_locked();
	uint64_t addr = 0;
	if (want && !(want & (align - 1)) && want <= NX2P_LOW_END - len && !free_claim_exact(want, len))
		addr = want;
	if (!addr) {
		/* Fallback: pick the free aligned slot nearest to want (or first fit if want == 0). */
		uint64_t best = 0, dist = UINT64_MAX;
		int best_i = -1;
		for (int i = 0; i < free_n; i++) {
			uint64_t lo = UP(free_s[i], align);
			if (lo < free_s[i] || lo > free_e[i] || free_e[i] - lo < len)
				continue;
			if (!want) {
				best = lo;
				best_i = i;
				break;
			}
			uint64_t hi_max = DOWN(free_e[i] - len, align);
			uint64_t cand = want <= lo ? lo : want >= hi_max ? hi_max : DOWN(want, align);
			if (cand < lo)
				cand = lo;
			uint64_t d = cand < want ? want - cand : cand - want;
			if (d < dist) {
				dist = d;
				best = cand;
				best_i = i;
			}
		}
		if (best_i >= 0 && !free_carve(best_i, best, len))
			addr = best;
	}
	if (addr && resv_add(addr, addr + len, pid)) {
		free_put(addr, len);
		addr = 0;
	}
	uint64_t big = addr ? 0 : free_largest_locked();
	nx2_mutex_unlock(&low_lock);
	if (!addr)
		NX2_LOGW(MEM, 3084, "pid %d: low-4GiB reserve failed want=%#llx len=%#llx (largest free %#llx)",
			 pid, (unsigned long long)want, (unsigned long long)len, (unsigned long long)big);
	return addr;
}

int nx2p_low_claim(uint64_t exact, uint64_t len, int pid)
{
	if (!exact || !len || ((exact | len) & (PAGE - 1)) || exact > NX2P_LOW_END || len > NX2P_LOW_END - exact)
		return NX2H_ENOSPACE;
	nx2_mutex_lock(&low_lock);
	init_locked();
	int rc = NX2H_ENOSPACE;
	if (!free_claim_exact(exact, len)) {
		if (!resv_add(exact, exact + len, pid))
			rc = 0;
		else
			free_put(exact, len);
	}
	nx2_mutex_unlock(&low_lock);
	return rc;
}

/* Pages in [addr, end) are no longer in use (low_lock held). Their chunk stays
 * mapped until none of its pages is: other threads work in the rest of it, and
 * on the console a chunk that is gone even for a moment ends the game. Who gets
 * the addresses next finds the chunk and has its pages zeroed (nx2p_low_commit). */
static int decommit_locked(uint64_t addr, uint64_t end)
{
	int rc = 0;
	for (struct low_chunk **pp = &chunks; *pp;) {
		struct low_chunk *c = *pp;
		if (c->end <= addr) {
			pp = &c->next;
			continue;
		}
		if (c->start >= end)
			break;
		uint64_t ov_lo = addr > c->start ? addr : c->start;
		uint64_t ov_hi = end < c->end ? end : c->end;
		c->nlive -= bits_put(c->live, (size_t)((ov_lo - c->start) / PAGE),
				     (size_t)((ov_hi - c->start) / PAGE), 0);
		if (!c->nlive) {
			int urc = chunk_unmap_free(pp);
			if (urc) {
				rc = urc;
				pp = &c->next;
			}
			continue;
		}
		pp = &c->next;
	}
	return rc;
}

int nx2p_low_commit(uint64_t addr, uint64_t len)
{
	if (!len || ((addr | len) & (PAGE - 1)) || addr > NX2P_LOW_END || len > NX2P_LOW_END - addr)
		return NX2H_EINVAL;
	uint64_t end = addr + len;
	nx2_mutex_lock(&low_lock);
	init_locked();
	uint64_t encl_lo = 0, encl_hi = 0;
	if (!resv_covered(addr, len, &encl_lo, &encl_hi)) {
		nx2_mutex_unlock(&low_lock);
		NX2_LOGW(MEM, 3084, "low-4GiB commit outside reservation addr=%#llx len=%#llx",
			 (unsigned long long)addr, (unsigned long long)len);
		return NX2H_EINVAL;
	}
	/* Track newly-made-live subranges for clean rollback on mid-commit failure. */
	struct low_made { uint64_t lo, hi; };
	struct low_made made_buf[64];
	struct low_made *made = made_buf;
	int nmade = 0, made_cap = 64;
	int rc = 0;
	uint64_t at = addr;
	while (at < end) {
		struct low_chunk *prev = NULL, *c = chunks;
		while (c && c->end <= at) {
			prev = c;
			c = c->next;
		}
		if (c && c->start <= at) {
			/* Already covered by an existing chunk: zero only newly-committed pages. */
			uint64_t to = c->end < end ? c->end : end;
			size_t p0 = (size_t)((at - c->start) / PAGE);
			size_t p1 = (size_t)((to - c->start) / PAGE);
			for (size_t i = p0, j; i < p1; i = j) {
				j = bits_run(c->live, i, p1);
				if (!bit_get(c->live, i)) {
					uint64_t zlo = c->start + (uint64_t)i * PAGE;
					uint64_t zhi = c->start + (uint64_t)j * PAGE;
					memset((void *)(uintptr_t)zlo, 0, zhi - zlo);
					c->nlive += bits_put(c->live, i, j, 1);
					if (nmade == made_cap) {
						int ncap = made_cap * 2;
						struct low_made *nm = made == made_buf
							? malloc((size_t)ncap * sizeof(*nm))
							: realloc(made, (size_t)ncap * sizeof(*nm));
						if (nm) {
							if (made == made_buf)
								memcpy(nm, made_buf, sizeof(made_buf));
							made = nm;
							made_cap = ncap;
						}
					}
					if (nmade < made_cap)
						made[nmade++] = (struct low_made){ zlo, zhi };
				}
			}
			at = to;
			continue;
		}
		/* Gap [at, gap_end) needs a new host mapping clipped to [bound_lo, bound_hi). */
		uint64_t bound_lo = encl_lo;
		if (prev && prev->end > bound_lo)
			bound_lo = prev->end;
		uint64_t bound_hi = encl_hi;
		if (c && c->start < bound_hi)
			bound_hi = c->start;
		uint64_t gap_end = end < bound_hi ? end : bound_hi;
		uint64_t want_len = gap_end - at;
		uint64_t cs, ce;
		/* Each chunk takes one of the loader's 4096 places. A heap that
		 * grows step by step therefore gets a quarter of what it has. */
		uint64_t run = 0, was = 0, grain = LOW_GRAIN;
		for (const struct low_chunk *q = chunks; q != c; q = q->next) {
			run = q->start == was ? run + (q->end - q->start) : q->end - q->start;
			was = q->end;
		}
		for (; was == at && grain < LOW_STEP_MAX && grain < run / 4; grain *= 2)
			;
		if (want_len < grain) {
			cs = DOWN(at, grain);
			ce = UP(gap_end, grain);
			if (cs < bound_lo)
				cs = bound_lo;
			if (ce > bound_hi)
				ce = bound_hi;
		} else {
			cs = at;
			ce = gap_end;   /* the boot image of ART: 64 MiB in one place instead of 16 */
		}
		uint64_t live_hi = gap_end < ce ? gap_end : ce;
		struct low_chunk *nc = chunk_make(cs, ce - cs, at, live_hi, &rc);
		while (!nc && ce - cs > LOW_CHUNK_MAX) {
			ce = cs + UP((ce - cs) / 2, PAGE);
			live_hi = gap_end < ce ? gap_end : ce;
			rc = 0;
			nc = chunk_make(cs, ce - cs, at, live_hi, &rc);
		}
		if (!nc) {
			for (int k = 0; k < nmade; k++)
				decommit_locked(made[k].lo, made[k].hi);
			break;
		}
		chunk_link(nc);
		if (nmade == made_cap) {
			int ncap = made_cap * 2;
			struct low_made *nm = made == made_buf
				? malloc((size_t)ncap * sizeof(*nm))
				: realloc(made, (size_t)ncap * sizeof(*nm));
			if (nm) {
				if (made == made_buf)
					memcpy(nm, made_buf, sizeof(made_buf));
				made = nm;
				made_cap = ncap;
			}
		}
		if (nmade < made_cap)
			made[nmade++] = (struct low_made){ at, live_hi };
		at = live_hi;
	}
	if (made != made_buf)
		free(made);
	nx2_mutex_unlock(&low_lock);
	if (rc)
		NX2_LOGW(MEM, 3084, "low-4GiB commit failed addr=%#llx len=%#llx: %s",
			 (unsigned long long)addr, (unsigned long long)len, nx2h_strerror(rc));
	return rc;
}

int nx2p_low_decommit(uint64_t addr, uint64_t len)
{
	if (!len || ((addr | len) & (PAGE - 1)) || addr > NX2P_LOW_END || len > NX2P_LOW_END - addr)
		return NX2H_EINVAL;
	nx2_mutex_lock(&low_lock);
	int rc = decommit_locked(addr, addr + len);
	nx2_mutex_unlock(&low_lock);
	return rc;
}

void nx2p_low_zero(uint64_t addr, uint64_t len)
{
	if (!len || ((addr | len) & (PAGE - 1)) || addr > NX2P_LOW_END || len > NX2P_LOW_END - addr)
		return;
	uint64_t end = addr + len;
	nx2_mutex_lock(&low_lock);
	for (struct low_chunk *c = chunks; c && c->start < end; c = c->next) {
		if (c->end <= addr)
			continue;
		uint64_t ov_lo = addr > c->start ? addr : c->start;
		uint64_t ov_hi = end < c->end ? end : c->end;
		size_t p0 = (size_t)((ov_lo - c->start) / PAGE);
		size_t p1 = (size_t)((ov_hi - c->start) / PAGE);
		for (size_t i = p0, j; i < p1; i = j) {
			j = bits_run(c->live, i, p1);
			if (bit_get(c->live, i))
				memset((void *)(uintptr_t)(c->start + (uint64_t)i * PAGE), 0, (j - i) * PAGE);
		}
	}
	nx2_mutex_unlock(&low_lock);
}

uint64_t nx2p_low_committed_in(uint64_t addr, uint64_t len)
{
	if (!len || addr > NX2P_LOW_END || len > NX2P_LOW_END - addr)
		return 0;
	uint64_t end = addr + len, bytes = 0;
	nx2_mutex_lock(&low_lock);
	for (struct low_chunk *c = chunks; c && c->start < end; c = c->next) {
		if (c->end <= addr)
			continue;
		uint64_t ov_lo = addr > c->start ? addr : c->start;
		uint64_t ov_hi = end < c->end ? end : c->end;
		bytes += ov_hi - ov_lo;
	}
	nx2_mutex_unlock(&low_lock);
	return bytes;
}

static void release_locked(uint64_t addr, uint64_t end, int pid)
{
	int i = resv_lower(addr);
	while (i < resv_n && resvs[i].start < end) {
		if (pid > 0 && resvs[i].pid != pid) {
			i++;
			continue;
		}
		uint64_t rs = resvs[i].start, re = resvs[i].end;
		uint64_t cs = addr > rs ? addr : rs;
		uint64_t ce = end < re ? end : re;
		decommit_locked(cs, ce);
		if (cs == rs && ce == re) {
			memmove(&resvs[i], &resvs[i + 1], (size_t)(resv_n - i - 1) * sizeof(*resvs));
			resv_n--;
		} else if (cs == rs) {
			resvs[i].start = ce;
			i++;
		} else if (ce == re) {
			resvs[i].end = cs;
			i++;
		} else {
			/* Split reservation in two; keep tracking if realloc fails. */
			if (!resv_grow(1)) {
				resvs[i].end = cs;
				memmove(&resvs[i + 2], &resvs[i + 1], (size_t)(resv_n - i - 1) * sizeof(*resvs));
				resvs[i + 1] = (struct low_resv){ ce, re, resvs[i].pid };
				resv_n++;
			}
			i += 2;
		}
		free_put(cs, ce - cs);
	}
}

void nx2p_low_release(uint64_t addr, uint64_t len, int pid)
{
	if (!len || ((addr | len) & (PAGE - 1)) || addr > NX2P_LOW_END || len > NX2P_LOW_END - addr)
		return;
	nx2_mutex_lock(&low_lock);
	release_locked(addr, addr + len, pid);
	nx2_mutex_unlock(&low_lock);
}

void nx2p_low_release_pid(int pid)
{
	if (pid <= 0)
		return;
	nx2_mutex_lock(&low_lock);
	for (;;) {
		int found = -1;
		for (int i = 0; i < resv_n; i++)
			if (resvs[i].pid == pid) {
				found = i;
				break;
			}
		if (found < 0)
			break;
		release_locked(resvs[found].start, resvs[found].end, pid);
	}
	nx2_mutex_unlock(&low_lock);
}
