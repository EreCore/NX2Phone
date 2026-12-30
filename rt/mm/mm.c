/* SPDX-License-Identifier: GPL-2.0-or-later
 * Guest memory: mmap, munmap, mprotect, brk, mremap, madvise.
 *
 * Kinds of areas (struct nx2_vma):
 *   ANON/FILE/STACK/BRK  data window: fresh pages (nx2h_data_map), R/RW/none
 *   RESV                 image window: address space reserved, nothing
 *                        mapped (anonymous PROT_NONE mmap). Has hidden
 *                        slack before and after for veneer islands.
 *   IMAGE                an ELF object mapped as one image (rt/elf/image.c)
 *   WDATA                data inside a reservation (malloc's heaps grow by
 *                        mprotect inside a PROT_NONE reservation): mapped as
 *                        an RW-only image, 2 MiB at a time
 *   SHARED               MAP_SHARED of a file: one object per inode at one
 *                        address for every process (single address space)
 * No area is ever writable and executable (Horizon refuses it); PROT_EXEC on
 * anonymous memory (a JIT) is refused with EACCES and reported.
 */
#include <arm_neon.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <lkl.h>

#include "../rt.h"
#include "../elf/rewrite.h"
#include "../elf/firefox.h"
#include "../elf/image.h"
#include "../elf/plan.h"
#include "labels.h"
#include "low.h"
#include "../proc/fiber.h"
#include "va.h"
#include "shmem_size.h"
#include "nx2diag.h"
#include "nx2h_pages.h"
#include "../sync/sync.h"

#define PAGE 4096ULL
#define UP(x, a) (((x) + (a) - 1) & ~((uint64_t)(a) - 1))
#define DOWN(x, a) ((x) & ~((uint64_t)(a) - 1))
#define TWO_MB (2ULL << 20)
#define IMAGE_GRAIN (64ULL << 10)   /* images begin at a multiple of it */
#define SLACK (1ULL << 20)
#define AT_ONCE (4ULL << 20)     /* a reservation that is memory from the start, see nx2_mm_mmap */
#define RESV_KEEP (8ULL << 20)   /* of a cut: ld.so aligns libraries that way, their veneers may need it */

#define L_PROT_READ 1
#define L_PROT_WRITE 2
#define L_PROT_EXEC 4
#define L_MAP_SHARED 0x01
#define L_MAP_PRIVATE 0x02
#define L_MAP_FIXED 0x10
#define L_MAP_ANONYMOUS 0x20
#define L_MAP_NORESERVE 0x4000
#define L_MAP_FIXED_NOREPLACE 0x100000
#define L_MREMAP_MAYMOVE 1
#define L_MREMAP_FIXED 2
#define L_MREMAP_DONTUNMAP 4
#define L_MADV_DONTNEED 4

enum { RESV = 100, WDATA, WDATA_JIT, LOW };
#define NX2_JIT_MAX_MAPS 1024
#define NX2_JIT_MAX_ALLOC (256ULL << 10)
#define JIT_UNIT (64ULL << 10)
/* RO keeps 3584 mappings for all programs together, the images of a full
 * desktop with Firefox need up to 1800 of them (session 48) */
#define JIT_UNITS_MAX 1400

struct shared_elf;
struct vma {
	uint64_t start, end;
	int kind, prot;
	int discarded;               /* replaced by anonymous MAP_FIXED NONE */
	struct nx2_image *img;       /* one reference per area */
	struct shared_elf *se;       /* shared immutable OAT ELF (counted in se->refs, not img->refs) */
	uint8_t waits;               /* IMAGE: for the program still a part of its reservation */
	uint8_t changed;             /* IMAGE, waits: no longer what the file says */
	uint64_t va_lo, va_hi;       /* address space owned (RESV: with slack) */
	uint8_t lent;                /* RESV: its addresses belong to a bundle of libraries */
	struct nx2_image *ready;     /* RESV, lent: what lies there already, waiting for the dynamic linker */
	void *stage;                 /* WDATA / WDATA_JIT */
	uint8_t *live;               /* WDATA: a bit per page the program may use */
	uint8_t *gone;               /* WDATA: a bit per page it has unmapped (behind live) */
	uint32_t nlive, ngone;       /* how many of either */
	uint64_t idle_seq;           /* WDATA without a live page: since when */
	uint8_t *jit_prot;           /* WDATA_JIT: per-4KiB-page Linux prot flags */
	uint64_t jit_gone;           /* WDATA_JIT (!jit_area): per-page unmapped bitmask */
	int jit_area;                /* RESV, WDATA_JIT: part of a JavaScript engine's code range */
	void *stage_block;           /* unit of such a range: what stage lies in (JIT_UNIT + PAGE) */
	int born_borrowed;           /* made by a fork child in its parent's memory */
	uint64_t born_seq;           /* when (fork snapshots nest)*/
	struct hblock *hb;           /* data_anywhere: the host block behind it */
	struct shobj *sh;            /* NX2_VMA_SHARED */
	int sh_fd;                   /* SHARED: descriptor it was mapped through (hint) */
	int sh_rw;                   /* SHARED: counted in sh->rw_refs */
	struct vma *next;
	uint32_t in;                 /* id of the process whose list it is in, as far as a hint needs it (near) */
};

/* ---- MAP_SHARED: one object per file (or per shared anonymous mapping)
 * at one address for every process - the single address space makes that
 * real sharing: a Wayland client's wl_shm pool and its compositor see the
 * same pixels, a fork child's writes reach its parent. Contents are read
 * from the file when the object is made and written back to the file when
 * the last mapping goes (and on msync): a compositor fills a memfd (keymap)
 * through a mapping, unmaps it, and its clients read or map the file.
 *
 * A file may grow and be mapped further on: SQLite does so with the index of
 * its log, dex2oat with its swap file and with what it adds to a vdex. The
 * object cannot grow where it is, so what is new becomes an object of its own
 * beside it: a file has several that never overlap (base). Until 0.1.0 the
 * whole object moved, and what was written through the mappings from before
 * went to the old copy and was lost: no app that was compiled on the console
 * could use its code. Only a mapping that begins in one and ends beyond it
 * still moves it (logged); some room for growth is reserved. */
struct shobj {
	uint64_t dev, ino;           /* 0/0: anonymous or detached */
	uint64_t base;               /* where in the file it begins */
	uint64_t addr, cap;
	int refs;
	int rw_refs;                 /* writable mappings among refs (sh_lock) */
	int unsaved;                 /* a writable mapping may have changed it since it was written back (sh_lock) */
	char *path;                  /* the file's name when it was mapped, or NULL */
	uint64_t born;               /* when the file was made, 0: not known */
	uint64_t stray_since;        /* not 0: nobody has it mapped, but its file lacks the contents (sh_lock) */
	int sysv;                    /* 1: a segment of shmget, stays without mappings; 2: removed, goes with the last */
	int loading;                 /* its contents are just being read; nobody has it mapped yet (sh_lock) */
	struct shobj *next;
};
struct shobj;
static struct shobj *shobjs;
static struct nx2_mutex sh_lock;
static struct shobj *sh_get(int fd, uint64_t off, uint64_t len);
static void sh_put(struct shobj *o);

struct shared_elf {
	struct nx2_file_key key;
	struct nx2_image *img;
	int refs;
	int state;                   /* 0: loading, 1: ready, -1: failed */
	struct shared_elf *next;
};
static struct shared_elf *shared_elfs;
static struct nx2_mutex se_lock;

/* data_anywhere: a host data block may be split between areas by partial
 * munmap; it goes back to the host when the last part goes */
struct hblock {
	uint64_t addr, len;
	int refs;
	struct nx2h_hold hold;   /* len != 0: address reserved, no backing */
	struct rofile *ro;       /* the memory is this one's, shared with other processes */
};

/* ---- read-only program files: one copy for all processes ----
 * A private file mapping is a copy in memory here. Each of LibreWolf's larger
 * processes had its own of both omni.ja (245 MiB) and read it again to get it.
 * All processes share one address space, so they can use the same copy at the
 * same address. Only files below /usr, where nothing is changed in place: an
 * update writes a new file, and the key holds inode, size and both times. */
#define ROFILE_MIN (1ULL << 20)
struct rofile {
	struct nx2_file_key key;
	uint64_t off, len, addr;
	int refs;
	int state;                   /* 0: being read, 1: complete, -1: could not be read */
	struct rofile *next;
};
static struct rofile *rofiles;
static struct nx2_mutex ro_lock;

/* ro_lock held */
static void ro_unlink(struct rofile *r)
{
	for (struct rofile **q = &rofiles; *q; q = &(*q)->next)
		if (*q == r) {
			*q = r->next;
			return;
		}
}

/* ro_lock held */
static void ro_drop(struct rofile *r)
{
	if (--r->refs)
		return;
	ro_unlink(r);
	if (r->state > 0)
		nx2h_data_unmap(r->addr, r->len);
	free(r);
}

static void ro_put(struct rofile *r)
{
	nx2_mutex_lock(&ro_lock);
	ro_drop(r);
	nx2_mutex_unlock(&ro_lock);
}

/* The program changes such a mapping after all (mprotect, MAP_FIXED): only
 * when nobody else uses it, and from then on it is an ordinary block. */
static int ro_own(struct nx2_proc *p, struct hblock *hb)
{
	struct rofile *r = hb ? hb->ro : NULL;
	if (!r)
		return 0;
	nx2_mutex_lock(&ro_lock);
	int others = r->refs - 1;
	if (!others) {
		ro_unlink(r);
		hb->ro = NULL;
		free(r);
	}
	nx2_mutex_unlock(&ro_lock);
	if (others)
		NX2_LOGW(MEM, 3066, "pid %d: %#llx+%#llx is used by %d more, not made writable", p->pid,
			 (unsigned long long)hb->addr, (unsigned long long)hb->len, others);
	return others ? -1 : 0;
}

static int anywhere(void) { return nx2h_info()->data_anywhere; }

static void hb_put(struct hblock *hb)
{
	if (hb && --hb->refs == 0) {
		if (hb->ro)
			ro_put(hb->ro);
		else if (hb->hold.len)
			nx2h_data_forget(&hb->hold);
		else
			nx2h_data_unmap(hb->addr, hb->len);
		free(hb);
	}
}

/* Only whole anonymous host blocks. Neither an ordinary mprotect(NONE)
 * nor a guard page on a live huge allocation relinquishes its contents. */
static void hb_discard(struct nx2_proc *p, struct hblock *hb)
{
	if (!hb || hb->hold.len || hb->len < (1ULL << 20) || p->borrowed_by)
		return;
	uint64_t at = hb->addr;
	for (struct vma *v = (struct vma *)p->vmas; v && at < hb->addr + hb->len; v = v->next) {
		if (v->end <= at)
			continue;
		if (v->start != at || v->hb != hb || !v->discarded || v->kind != NX2_VMA_ANON)
			return;
		at = v->end;
	}
	if (at == hb->addr + hb->len)
		nx2h_data_discard(&hb->hold, hb->addr, hb->len, p->pid);
}

static int hb_reclaim(struct hblock *hb)
{
	if (!hb || !hb->hold.len)
		return 0;
	uint64_t addr = hb->addr;
	if (nx2h_data_map_private(&addr, hb->len, hb->hold.pid))
		return -NX2_ENOMEM;
	/* Only the requested subrange will subsequently become accessible. */
	if (nx2h_data_protect(addr, hb->len, 0)) {
		nx2h_data_unmap(addr, hb->len);
		return -NX2_ENOMEM;
	}
	nx2h_data_forget(&hb->hold);
	return 0;
}

static int hprot(int lprot)
{
	return (lprot & L_PROT_READ ? NX2H_PROT_R : 0) | (lprot & L_PROT_WRITE ? NX2H_PROT_W : 0);
}

static struct nx2_mutex *plock(struct nx2_proc *p) { return (struct nx2_mutex *)p->lock; }

/* What belongs to the memory of a process beside its areas. It hangs on
 * mmap_hint, which nothing else uses and which goes with the memory when that
 * gets another owner (share.c). */
struct prep;
struct mm {
	int bionic;                  /* a program of the phone system */
	struct prep *prep;           /* libraries that are in place before the linker asks for them */
	uint32_t id;                 /* whose the pages are (nx2h_pages.h); never 0 */
	struct nx2_labels labels;    /* what /proc/self/maps calls the areas */
	struct vma *hint[64];        /* areas looked up last (near) */
	uint64_t at[64];             /* where they began then, 0: no hint. Side by side: to follow 64 pointers costs the console 64 waits for its memory */
};

/* Lock held. NULL without memory: then nothing has a name and the program is
 * treated like one of glibc's. */
static struct mm *mm_of(struct nx2_proc *p)
{
	struct mm *m = (struct mm *)(uintptr_t)p->mmap_hint;
	if (!m && (m = calloc(1, sizeof(*m)))) {
		static uint32_t ids;
		while (!(m->id = __atomic_add_fetch(&ids, 1, __ATOMIC_RELAXED)))
			;
		__atomic_store_n(&p->mmap_hint, (uint64_t)(uintptr_t)m, __ATOMIC_RELEASE);
	}
	return m;
}

uint32_t nx2_mm_id(struct nx2_proc *p)
{
	const struct mm *m = (const struct mm *)(uintptr_t)__atomic_load_n(&p->mmap_hint, __ATOMIC_ACQUIRE);
	return m ? m->id : UINT32_MAX;   /* no memory yet: whatever it points to is not its own */
}

static struct vma *prep_next(struct nx2_proc *p, uint64_t len);
static void prep_free(struct mm *m);

static int is_bionic(struct nx2_proc *p)
{
	const struct mm *m = (const struct mm *)(uintptr_t)p->mmap_hint;
	return m && m->bionic;
}

static void unname(struct nx2_proc *p, uint64_t lo, uint64_t hi)
{
	struct mm *m = (struct mm *)(uintptr_t)p->mmap_hint;
	if (m)
		nx2_labels_cut(&m->labels, lo, hi);
}

/* The file behind fd as /proc/self/maps shows it. */
struct origin { uint64_t dev, ino; char path[256]; };
static void origin_of(int fd, struct origin *o)
{
	struct lkl_stat st;
	char procp[40];
	memset(o, 0, sizeof(*o));
	if (!lkl_sys_fstat(fd, &st)) {
		o->dev = st.st_dev;
		o->ino = st.st_ino;
	}
	snprintf(procp, sizeof(procp), "/proc/self/fd/%d", fd);
	if (lkl_sys_readlink(procp, o->path, sizeof(o->path) - 1) <= 0)
		snprintf(o->path, sizeof(o->path), "fd %d", fd);
}

static void name_file(struct nx2_proc *p, uint64_t lo, uint64_t hi, uint64_t off, const struct origin *o)
{
	struct mm *m = mm_of(p);
	if (m)
		nx2_labels_file(&m->labels, lo, hi, off, o->dev, o->ino, o->path);
}

int nx2_mm_init_proc(struct nx2_proc *p)
{
	p->vmas = NULL;
	p->mmap_hint = 0;
	const char *je = getenv("NX2_WX_JIT");
	p->jit_ok = (je && je[0] == '1') ? 1 : 0;
	p->jit_maps = 0;
	p->has_tramp = 0;
	p->env_buf = 0;
	p->env_used = p->env_cap = 0;
	/* brk: 1 GiB of address space, committed in 2 MiB steps (none when the
	 * host places data: brk then never grows, glibc uses mmap) */
	if (anywhere()) {
		p->brk_start = p->brk_cur = p->brk_end = 0;
		return 0;
	}
	uint64_t b = nx2_va_alloc(NX2_VA_DATA, 1ULL << 30, TWO_MB, 0);
	if (!b)
		return -NX2_ENOMEM;
	p->brk_start = p->brk_cur = b;
	p->brk_end = b;   /* committed end */
	return 0;
}

/* ---- finding an area ----
 * The areas of a process are a list in the order of their addresses. A Java
 * program has two thousand of them and changes the rights of some 6,000 times
 * while it starts, and each time the list was walked from its beginning, more
 * than once: up to 0.6 ms on the console, whose memory answers slowly, two
 * seconds for each app (run 0021). So a process remembers areas it has looked
 * up, by address, and a walk begins at the nearest one before its goal.
 *
 * A hint may be old: the area is gone, or in use elsewhere by now. Therefore
 * the memory of an area is never anything else (vma_free keeps it), and `in`
 * says whose list it is in. Whoever takes one out of a list clears that. */
static struct nx2_mutex vma_lock;
static struct vma *vma_spare;

static struct vma *vma_get(void)
{
	nx2_mutex_lock(&vma_lock);
	if (!vma_spare) {
		struct vma *b = calloc(64, sizeof(*b));
		for (int i = 0; b && i < 64; i++) {
			b[i].next = vma_spare;
			vma_spare = &b[i];
		}
	}
	struct vma *v = vma_spare;
	if (v)
		vma_spare = v->next;
	nx2_mutex_unlock(&vma_lock);
	if (v)
		memset(v, 0, sizeof(*v));
	return v;
}

static void vma_free(struct vma *v)
{
	if (!v)
		return;
	v->in = 0;
	v->start = v->end = 0;
	nx2_mutex_lock(&vma_lock);
	v->next = vma_spare;
	vma_spare = v;
	nx2_mutex_unlock(&vma_lock);
}

static unsigned hint_of(uint64_t a) { return (unsigned)(((a >> 12) * 0x9E3779B97F4A7C15ULL) >> 58); }

static void hint_set(struct mm *m, uint64_t a, struct vma *v)
{
	const unsigned i = hint_of(a);
	v->in = m->id;
	m->hint[i] = v;
	m->at[i] = v->start;
}

/* The largest of 64 numbers that is not above a; 0: none */
static uint64_t largest_below(const uint64_t *n, uint64_t a)
{
	uint64x2_t best = vdupq_n_u64(0), limit = vdupq_n_u64(a);
	for (int i = 0; i < 64; i += 2) {
		const uint64x2_t v = vld1q_u64(n + i), fit = vandq_u64(v, vcleq_u64(v, limit));
		best = vbslq_u64(vcgtq_u64(fit, best), fit, best);
	}
	const uint64_t x = vgetq_lane_u64(best, 0), y = vgetq_lane_u64(best, 1);
	return x > y ? x : y;
}

/* An area that begins at or before a, as close to it as known; NULL: begin with the list */
static struct vma *near(struct nx2_proc *p, uint64_t a)
{
	struct mm *m = p->vmas ? mm_of(p) : NULL;   /* a list that was given away leaves its hints */
	for (uint64_t at; m && (at = largest_below(m->at, a));) {
		int i = 0;
		while (i < 64 && m->at[i] != at)
			i++;
		if (i == 64)
			return NULL;
		struct vma *v = m->hint[i];
		if (v->in == m->id && v->start <= a)
			return v;
		m->at[i] = v->in == m->id ? v->start : 0;      /* it was old: gone, or it begins further up now */
	}
	return NULL;
}

static struct vma *find(struct nx2_proc *p, uint64_t a)
{
	struct mm *m = p->vmas ? mm_of(p) : NULL;
	struct vma *v = m ? m->hint[hint_of(a)] : NULL;
	if (v && v->in == m->id && v->start <= a && a < v->end)
		return v;
	if (!(v = near(p, a)))
		v = (struct vma *)p->vmas;
	for (; v && v->start <= a; v = v->next)
		if (a < v->end) {
			if (m && v->kind != NX2_VMA_SHARED)   /* those may lie over each other */
				hint_set(m, a, v);
			return v;
		}
	return NULL;
}

/* Where the first area that ends behind a hangs in the list */
static struct vma **place(struct nx2_proc *p, uint64_t a)
{
	struct vma *v = near(p, a);
	if (v && v->end > a)   /* that may be the one: a step back */
		v = v->start ? near(p, v->start - 1) : NULL;
	struct vma **pp = v ? &v->next : (struct vma **)&p->vmas;
	while (*pp && (*pp)->end <= a)
		pp = &(*pp)->next;
	return pp;
}

static uint64_t vma_seq;

static void link_vma(struct nx2_proc *p, struct vma *nv)
{
	struct mm *m = mm_of(p);
	struct vma *b = nv->start ? near(p, nv->start - 1) : NULL;
	struct vma **pp = b ? &b->next : (struct vma **)&p->vmas;
	while (*pp && (*pp)->start < nv->start)
		pp = &(*pp)->next;
	nv->next = *pp;
	*pp = nv;
	if (m && nv->kind != NX2_VMA_SHARED)
		hint_set(m, nv->start, nv);
}

static void insert(struct nx2_proc *p, struct vma *nv)
{
	if (p->borrowed_by)
		nv->born_borrowed = 1;
	nv->born_seq = __atomic_add_fetch(&vma_seq, 1, __ATOMIC_RELAXED);
	link_vma(p, nv);
}

/* A part of an area is as old as the area. Until 0.5.5 it counted as new: when
 * a fork child had divided one of its parent's areas (mprotect of a part, a
 * commit in a reservation), the parent lost the part with the child's end. */
static void insert_part(struct nx2_proc *p, struct vma *nv, const struct vma *of)
{
	nv->born_borrowed = of->born_borrowed;
	nv->born_seq = of->born_seq;
	link_vma(p, nv);
}

static struct vma *new_vma(uint64_t s, uint64_t e, int kind, int prot)
{
	struct vma *v = vma_get();
	if (v) {
		v->start = s;
		v->end = e;
		v->kind = kind;
		v->prot = prot;
		v->va_lo = s;
		v->va_hi = e;
	}
	return v;
}

/* Splits an area of data (ANON/FILE/STACK) or of an image at `at` (start < at
 * < end): v keeps [start, at), the new area [at, end) gets the same kind,
 * rights, host block or image (one more reference) and fork bookkeeping. 0.4.1 changed the rights of a
 * whole area when a part was protected: a fork snapshot then copied pages it
 * believed readable that were PROT_NONE on the host (sandbox 0.5.0, Plasma:
 * fault in snap_add, the whole process ended). Lock held. */
static int split_data(struct nx2_proc *p, struct vma *v, uint64_t at)
{
	if (at <= v->start || at >= v->end)
		return 0;
	struct vma *t = new_vma(at, v->end, v->kind, v->prot);
	if (!t)
		return -NX2_ENOMEM;
	t->discarded = v->discarded;
	t->hb = v->hb;
	if (t->hb)
		t->hb->refs++;
	t->waits = v->waits;
	t->changed = v->changed;
	if ((t->se = v->se)) {
		nx2_mutex_lock(&se_lock);
		t->se->refs++;
		nx2_mutex_unlock(&se_lock);
		t->img = v->img;
	} else if ((t->img = v->img)) {
		t->img->refs++;
	}
	t->va_hi = v->va_hi > at ? v->va_hi : at;
	v->end = at;
	if (v->va_hi > at)
		v->va_hi = at;
	insert_part(p, t, v);
	return 0;
}

static int views_keep(struct nx2_proc *p, const struct vma *v);

/* fresh RW pages in the data window, then the requested rights */
static long commit_data(uint64_t a, uint64_t len, int lprot)
{
	uint64_t at = a;
	int rc = nx2h_data_map(&at, len);
	if (rc) {
		NX2_LOGW(MEM, 3011, "data map %llu KiB failed: %s", (unsigned long long)(len >> 10), nx2h_strerror(rc));
		return -NX2_ENOMEM;
	}
	if (hprot(lprot) != (NX2H_PROT_R | NX2H_PROT_W) && (rc = nx2h_data_protect(a, len, hprot(lprot)))) {
		nx2h_data_unmap(at, len);   /* do not leave the pages mapped */
		return -NX2_ENOMEM;
	}
	return 0;
}

/* ---- what the program uses of a WDATA piece ----
 * A piece can only be mapped and unmapped as a whole. mozjemalloc (Firefox
 * 162, LibreWolf) gives memory back in other portions than it asked for, by
 * munmap or MAP_FIXED PROT_NONE. Until 0.5.5 such a part stayed for as long as
 * the process ran: 1347 MiB in LibreWolf's main process after five minutes,
 * copied with every fork, until no tab could start any more. Now each piece
 * knows its live pages and goes back once it has none (wdata_sweep). A page
 * that is not live holds anything; it is cleared when it becomes live. */
#define WDATA_IDLE_MAX (32ULL << 20)   /* kept per process for the next commits: mapping costs ~1 ms per MiB */
#define WDATA_IDLE_PIECE (4ULL << 20)  /* larger pieces are never kept */

static int bit_get(const uint8_t *m, size_t i) { return m[i >> 3] >> (i & 7) & 1; }

/* ---- what system calls may touch ----
 * Every change of the areas ends with this: the pages of [lo, hi) are entered
 * as the program sees them now. It only ever takes back what the program gave
 * back, so a pointer that is good all the time is good at every moment; what
 * the host takes away it takes out itself, before. Lock held. */
static unsigned page_rights(const struct vma *v, uint64_t a)
{
	const unsigned lin = (unsigned)v->prot;
	size_t i = (a - v->start) / PAGE;
	if (v->discarded || v->waits || (v->hb && v->hb->hold.len))
		return 0;
	switch (v->kind) {
	case WDATA:
		if (!v->live || !bit_get(v->live, i) || (v->gone && bit_get(v->gone, i)))
			return 0;
		break;
	case WDATA_JIT:
		if (v->jit_gone && i < 64 && (v->jit_gone & (1ULL << i)))
			return 0;
		return v->jit_prot ? (v->jit_prot[i] & L_PROT_READ ? NX2H_PAGES_R : 0) | (v->jit_prot[i] & L_PROT_WRITE ? NX2H_PAGES_W : 0) : 0;
	case RESV:
		return 0;
	case LOW:
		if (!lin)
			return 0;
		break;
	}
	return (lin & L_PROT_READ ? NX2H_PAGES_R : 0) | (lin & L_PROT_WRITE ? NX2H_PAGES_R | NX2H_PAGES_W : 0);
}

static void enter(uint64_t lo, uint64_t hi, unsigned rights, uint32_t owner)
{
	if (nx2h_pages_set(lo, hi - lo, rights, owner))
		NX2_LOGE(MEM, 3049, "no memory for the page table: system calls refuse %#llx+%#llx", (unsigned long long)lo,
			 (unsigned long long)(hi - lo));
}

/* Where the pages from a on, which have the rights r, end or have other ones; e at the latest */
static uint64_t same_rights(const struct vma *v, uint64_t a, uint64_t e, unsigned r)
{
	uint64_t b = a + PAGE;
	while (b < e) {
		const size_t i = (b - v->start) / PAGE;
		if (v->kind == WDATA && v->live && !(i & 7) && e - b >= 8 * PAGE) {      /* eight at a time where all are alike */
			const uint8_t live = v->live[i >> 3], gone = v->gone ? v->gone[i >> 3] : 0;
			if (r ? live == 0xff && !gone : !live) {
				b += 8 * PAGE;
				continue;
			}
		}
		if (page_rights(v, b) != r)
			break;
		b += PAGE;
	}
	return b < e ? b : e;
}

static void publish(struct nx2_proc *p, uint64_t lo, uint64_t hi)
{
	const struct mm *m = mm_of(p);
	uint64_t at = lo;
	if (!m || lo >= hi)
		return;
	const struct vma *from = near(p, lo);
	for (const struct vma *v = from ? from : (struct vma *)p->vmas; v && v->start < hi; v = v->next) {
		if (v->end <= at)
			continue;
		uint64_t s = v->start > at ? v->start : at, e = v->end < hi ? v->end : hi;
		if (at < s)
			nx2h_pages_clear(at, s - at, m->id);
		/* The one object for everybody, a library that others have, too, and
		 * memory of a device: whoever still has it may use it. */
		const uint32_t owner = v->kind == NX2_VMA_SHARED ||
				       (v->kind == NX2_VMA_IMAGE && (v->img->shared || v->se)) ? NX2H_PAGES_ALL : m->id;
		const int per_page = v->kind == WDATA || v->kind == WDATA_JIT;
		for (uint64_t a = s, b; a < e; a = b) {
			unsigned r = v->kind == NX2_VMA_SHARED && v->sh ? NX2H_PAGES_R | NX2H_PAGES_W : page_rights(v, a);
			b = per_page ? same_rights(v, a, e, r) : e;
			if (r)
				enter(a, b, r, owner);
			else
				nx2h_pages_clear(a, b - a, m->id);
		}
		at = e;
	}
	if (at < hi)
		nx2h_pages_clear(at, hi - at, m->id);
	if (p->brk_start && lo < p->brk_end && hi > p->brk_start) {
		uint64_t top = UP(p->brk_cur, PAGE);
		if (top > p->brk_start)
			enter(p->brk_start, top, NX2H_PAGES_R | NX2H_PAGES_W, m->id);
		if (p->brk_end > top)
			nx2h_pages_clear(top, p->brk_end - top, m->id);
	}
}

static void publish_all(struct nx2_proc *p)
{
	for (const struct vma *v = (struct vma *)p->vmas; v; v = v->next)
		publish(p, v->start, v->end);
	publish(p, p->brk_start, p->brk_end);
}

/* sets or clears the bits [i, end); returns how many changed */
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
			m[i >> 3] ^= (uint8_t)(1 << (i & 7));
			n++;
		}
		i++;
	}
	return n;
}

/* the end of the run of equal bits that starts at i */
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

/* The program may use [lo, hi) of v from now on. fresh: with zero pages all
 * over (mmap); else what it has already keeps its contents (mprotect). */
static void wdata_use(struct vma *v, uint64_t lo, uint64_t hi, int fresh)
{
	size_t i = (lo - v->start) / PAGE, end = (hi - v->start) / PAGE;
	if (fresh) {
		memset((void *)lo, 0, hi - lo);
	} else if (v->nlive != (v->end - v->start) / PAGE) {
		for (size_t j = i, k; j < end; j = k) {
			k = bits_run(v->live, j, end);
			if (!bit_get(v->live, j))
				memset((void *)(v->start + j * PAGE), 0, (k - j) * PAGE);
		}
	}
	v->nlive += bits_put(v->live, i, end, 1);
	v->idle_seq = 0;
}

static void wdata_idle(struct vma *v)
{
	static uint64_t seq;
	v->idle_seq = v->nlive ? 0 : __atomic_add_fetch(&seq, 1, __ATOMIC_RELAXED);
}

/* The program gives [lo, hi) of v back: until its next commit, or for good
 * (gone: munmap). The caller sweeps when it is done with the list. Fork
 * relatives in the same memory have a map of live pages each (snapshots). */
static void wdata_unuse(struct nx2_proc *p, struct vma *v, uint64_t lo, uint64_t hi, int gone)
{
	size_t i = (lo - v->start) / PAGE, end = (hi - v->start) / PAGE;
	v->nlive -= bits_put(v->live, i, end, 0);
	if (gone && !p->borrowed_by)
		v->ngone += bits_put(v->gone, i, end, 1);
	if (!v->idle_seq)
		wdata_idle(v);
}

/* Reserve all backing memory before publishing any part of the range.
 * The guest needs consecutive addresses, not consecutive host pages. When
 * a large allocation fails (Unity, run 0045), try smaller pieces. Bound the
 * number of extra mappings and never split an actual RO service failure. */
static struct vma *commit_wdata(uint64_t a, uint64_t len, uint64_t lo, uint64_t hi)
{
	struct vma *first = NULL, **tail = &first;
	const uint64_t end = a + len;
	uint64_t limit = len, mapped_end = a;
	for (unsigned pieces = 0; a < end; pieces++) {
		if (pieces == 64)
			goto fail;
		uint64_t part = end - a < limit ? end - a : limit;
		void *st = nx2h_stage_alloc(part);
		while (!st && part > (1ULL << 20)) {
			limit = part = part > (4ULL << 20) ? 4ULL << 20 : UP(part / 2, PAGE);
			st = nx2h_stage_alloc(part);
		}
		if (!st)
			goto fail;
		struct vma *v = new_vma(a, a + part, WDATA, L_PROT_READ | L_PROT_WRITE);
		if (!v) {
			nx2h_stage_free(st, part);
			goto fail;
		}
		*tail = v;
		tail = &v->next;
		v->stage = st;
		size_t map = (part / PAGE + 7) / 8;
		v->live = calloc(2, map);
		if (!v->live)
			goto fail;
		v->gone = v->live + map;
		uint64_t start = lo > a ? lo : a, stop = hi < v->end ? hi : v->end;
		if (start < stop)
			v->nlive = bits_put(v->live, (start - a) / PAGE, (stop - a) / PAGE, 1);
		a = v->end;
	}

	for (struct vma *v = first; v; v = v->next) {
		uint64_t part = v->end - v->start;
		memset(v->stage, 0, part);
		struct nx2h_range r = { 0, part, NX2H_PROT_R | NX2H_PROT_W };
		NX2_OP(CODE, 4110, "image-window data %#llx %llu KiB", (unsigned long long)v->start, (unsigned long long)(part >> 10));
		int rc = nx2h_image_map(v->start, v->stage, part, &r, 1);
		if (rc == NX2H_EAGAIN) {
			void *other = nx2h_stage_alloc(part);
			if (other) {
				memset(other, 0, part);
				rc = nx2h_image_map(v->start, other, part, &r, 1);
				nx2h_stage_free(rc ? other : v->stage, part);
				if (!rc)
					v->stage = other;
			}
		}
		if (rc)
			goto fail;
		mapped_end = v->end;
	}
	return first;

fail:
	while (first) {
		struct vma *next = first->next;
		uint64_t part = first->end - first->start;
		if (first->start >= mapped_end || !nx2h_image_unmap(first->start, first->stage, part))
			nx2h_stage_free(first->stage, part);
		else
			NX2_LOGE(MEM, 3054, "retaining mapped reservation data after failed rollback");
		free(first->live);
		vma_free(first);
		first = next;
	}
	return NULL;
}

static void drop_vma(struct nx2_proc *p, struct vma *v);

static void unlink_vma(struct nx2_proc *p, struct vma *v)
{
	struct vma *b = v->start ? near(p, v->start - 1) : NULL;
	struct vma **pp = b ? &b->next : (struct vma **)&p->vmas;
	while (*pp != v)
		pp = &(*pp)->next;
	*pp = v->next;
	v->in = 0;
}

/* two parts of one reservation become one again, so the next commit there is
 * one piece */
static void resv_join(struct vma *a)
{
	struct vma *b = a ? a->next : NULL;
	if (!b || a->kind != RESV || b->kind != RESV || a->lent || b->lent || a->end != b->start || a->va_hi != a->end ||
	    b->va_lo != b->start || a->jit_area || b->jit_area || a->born_seq != b->born_seq)
		return;
	a->end = b->end;
	a->va_hi = b->va_hi;
	a->next = b->next;
	vma_free(b);
}

/* The program cut a part off a reservation: its addresses go back at once,
 * not with the rest. Each sandbox of the browser reserves 16 GiB to keep 8
 * aligned ones; three of them filled the window. */
static void resv_cut(struct vma *v)
{
	if (v->lent)
		return;
	const uint64_t len = v->end - v->start;
	uint64_t keep = len >= NX2_VA_HUGE ? 0 : len / 8 > RESV_KEEP ? UP(len / 8, TWO_MB) : RESV_KEEP;   /* a large library has more veneers */
	uint64_t lo = v->start - keep, hi = v->end + keep;
	if (v->va_lo < lo) {
		nx2_va_free(NX2_VA_IMAGE, v->va_lo, lo - v->va_lo);
		v->va_lo = lo;
	}
	if (v->va_hi > hi) {
		nx2_va_free(NX2_VA_IMAGE, hi, v->va_hi - hi);
		v->va_hi = hi;
	}
}

/* v has no live page: its memory goes back to the host, the addresses the
 * program still owns stay reserved. Returns 0 when v is gone. */
static int wdata_release(struct nx2_proc *p, struct vma *v)
{
	uint64_t start = v->start, end = v->end;
	size_t np = (end - start) / PAGE;
	struct vma *keep = NULL, **tail = &keep;
	for (size_t i = 0, j; i < np; i = j) {
		j = bits_run(v->gone, i, np);
		if (bit_get(v->gone, i))
			continue;
		if (!(*tail = new_vma(start + i * PAGE, start + j * PAGE, RESV, 0))) {
			while (keep) {
				struct vma *n = keep->next;
				vma_free(keep);
				keep = n;
			}
			return -1;
		}
		tail = &(*tail)->next;
	}
	if (nx2h_image_unmap(start, v->stage, end - start)) {
		while (keep) {
			struct vma *n = keep->next;
			vma_free(keep);
			keep = n;
		}
		v->idle_seq = UINT64_MAX;   /* stays mapped and can be committed again */
		return -1;
	}
	nx2h_stage_free(v->stage, end - start);
	for (size_t i = 0, j; i < np; i = j) {
		j = bits_run(v->gone, i, np);
		if (bit_get(v->gone, i))
			nx2_va_free(NX2_VA_IMAGE, start + i * PAGE, (j - i) * PAGE);
	}
	unlink_vma(p, v);
	while (keep) {
		struct vma *n = keep->next, *prev = NULL;
		insert_part(p, keep, v);
		resv_join(keep);
		for (struct vma *q = (struct vma *)p->vmas; q && q != keep; q = q->next)
			prev = q;
		resv_join(prev);
		keep = n;
	}
	free(v->live);
	vma_free(v);
	return 0;
}

/* Pieces without a live page go back, except for a few small ones: the
 * oldest first. Lock held; the caller must not keep positions in the list. */
static void wdata_sweep(struct nx2_proc *p)
{
	if (p->borrowed_by)
		return;
	for (;;) {
		uint64_t idle = 0;
		struct vma *old = NULL;
		for (struct vma *v = (struct vma *)p->vmas; v; v = v->next) {
			if (v->kind != WDATA || v->nlive || v->idle_seq == UINT64_MAX)
				continue;
			uint64_t len = v->end - v->start;
			if (len > WDATA_IDLE_PIECE || v->ngone == len / PAGE) {
				old = v;
				idle = UINT64_MAX;
				break;
			}
			idle += len;
			if (!old || v->idle_seq < old->idle_seq)
				old = v;
		}
		if (!old || idle <= WDATA_IDLE_MAX || wdata_release(p, old))
			return;
	}
}

/* Transfer exactly [lo, hi) to a new image or WDATA. Trimmed visible
 * reservations must never own live veneer pages. Return unused hidden
 * slack immediately so the next aligned library can follow this one. */
static void consume_resv(struct nx2_proc *p, struct vma *r, uint64_t lo, uint64_t hi, struct vma *head)
{
	if (head) {
		head->va_lo = r->va_lo;
		insert_part(p, head, r);
	} else if (lo > r->va_lo) {
		nx2_va_free(NX2_VA_IMAGE, r->va_lo, lo - r->va_lo);
	}
	if (hi < r->end) {
		r->start = r->va_lo = hi;
	} else {
		if (hi < r->va_hi)
			nx2_va_free(NX2_VA_IMAGE, hi, r->va_hi - hi);
		unlink_vma(p, r);
		vma_free(r);
	}
}

/* How much of its heap the program has in one go right before v. */
static uint64_t data_before(const struct nx2_proc *p, const struct vma *v)
{
	uint64_t run = 0, end = 0;
	for (const struct vma *q = (const struct vma *)p->vmas; q && q != v; q = q->next) {
		run = q->kind != WDATA ? 0 : q->start == end ? run + (q->end - q->start) : q->end - q->start;
		end = q->end;
	}
	return end == v->start ? run : 0;
}

/* The caller passes the single RESV covering a. Commit no more than
 * that area, and leave the reservation intact on allocation failure. */
static long resv_commit(struct nx2_proc *p, struct vma *v, uint64_t a, uint64_t len)
{
	if (len > v->end - a)
		return -NX2_ENOMEM;
	if (v->lent) {
		NX2_LOGW(MEM, 3093, "pid %d: %#llx+%#llx was kept for a library, not for data", p->pid, (unsigned long long)a, (unsigned long long)len);
		return -NX2_ENOMEM;
	}
	/* a chunk (mozjemalloc: 1 MiB) is a piece of its own and can go back
	 * alone. Heaps that grow in small steps take as much again as they have,
	 * up to 2 MiB: bionic's allocator keeps an area for each size of block,
	 * 33 in every program, and most never get beyond the first step, which
	 * therefore is no larger than asked for. With 2 MiB for each a small
	 * service held 38 MiB it never used. */
	uint64_t grain = 1ULL << 20;
	if (len <= (512ULL << 10)) {
		const uint64_t run = data_before(p, v);
		for (grain = run ? 256ULL << 10 : 64ULL << 10; grain < TWO_MB && grain < run; grain *= 2)
			;
	}
	uint64_t s = DOWN(a, grain), e = UP(a + len, grain);
	if (s < v->start) s = v->start;
	if (e > v->end) e = v->end;
	struct vma *head = NULL;
	if (v->start < s && !(head = new_vma(v->start, s, RESV, 0)))
		return -NX2_ENOMEM;
	struct vma *data = commit_wdata(s, e - s, a, a + len);
	if (!data) {
		vma_free(head);
		return -NX2_ENOMEM;
	}
	struct vma of = *v;   /* consume_resv may free it */
	consume_resv(p, v, s, e, head);
	while (data) {
		struct vma *next = data->next;
		insert_part(p, data, &of);
		data = next;
	}
	return 0;
}

/* ---- ELF objects ----
 * The host maps an object as one image, code can appear in no other way. For
 * the program it is what its dynamic linker made of it: an area per segment,
 * one for the zero pages behind its file part, one for each gap.
 *
 *   glibc   maps the file once over the whole length, then the other
 *           segments over it (MAP_FIXED), then zero pages for .bss
 *   bionic  reserves the length (PROT_NONE), cuts off what it needed for the
 *           alignment, then maps segment by segment into it, and .bss
 *
 * Either way the image is made with the first segment, whole. An area that
 * waits has its contents in place, but the program has not mapped it yet and
 * still sees its reservation there. */

/* The areas of an image, a chain by address. [lo, hi) is mapped for the
 * program, the rest waits. Each area holds a reference to img: on success
 * img->refs is their number. NULL without memory, img is unchanged then. */
static struct vma *image_areas(struct nx2_image *img, uint64_t lo, uint64_t hi)
{
	struct nx2_elf_image *x = nx2_elf_image(img);
	struct vma *first = NULL, **tail = &first;
	uint64_t at = x->seg[0].start;
	int n = 0;
	for (int i = 0; i < x->nseg; i++) {
		const struct nx2_seg *s = &x->seg[i];
		/* gap, file part, zero pages */
		const struct { uint64_t start, end; int prot; } part[3] = {
			{ at, s->start, 0 }, { s->start, s->file_end, s->prot }, { s->file_end, s->end, s->prot },
		};
		for (int k = 0; k < 3; k++) {
			uint64_t from = part[k].start > at ? part[k].start : at;
			if (from >= part[k].end)
				continue;
			struct vma *v = *tail = new_vma(from, part[k].end, NX2_VMA_IMAGE, part[k].prot);
			if (!v) {
				while (first) {
					v = first->next;
					vma_free(first);
					first = v;
				}
				return NULL;
			}
			v->img = img;
			v->waits = !k || from < lo || part[k].end > hi;
			if (v->waits)
				v->prot = 0;
			tail = &v->next;
			at = part[k].end;
			n++;
		}
	}
	img->refs = n;
	return first;
}

/* puts them into the list of p and gives them their names */
static void insert_image(struct nx2_proc *p, struct vma *areas, const struct origin *o)
{
	struct nx2_elf_image *x = nx2_elf_image(areas->img);
	unname(p, x->seg[0].start, x->seg[x->nseg - 1].end);
	for (struct vma *v = areas, *next; v; v = next) {
		next = v->next;
		insert(p, v);
		for (int i = 0; i < x->nseg && !v->waits; i++)
			if (v->start >= x->seg[i].start && v->start < x->seg[i].file_end)
				name_file(p, v->start, v->end, x->seg[i].off + (v->start - x->seg[i].start), o);
	}
}

/* the last area of an image goes */
static void image_put(struct nx2_proc *p, struct nx2_image *img)
{
	if (img->refs == 1)
		for (struct nx2_image **pp = &p->images; *pp; pp = &(*pp)->next)
			if (*pp == img) {
				*pp = img->next;
				break;
			}
	nx2_image_free(img);
}

/* Loads the object into the reservation r (NULL: anywhere). [lo, hi), counted
 * from the first page of the object, is what the program maps with this call. */
static long map_image(struct nx2_proc *p, struct nx2_elf_load *l, struct vma *r, uint64_t lo, uint64_t hi)
{
	struct origin o;
	struct nx2_image *img;
	origin_of(l->fd, &o);
	l->path = o.path;
	l->existing = p->images;
	l->may_share = 1;
	long rc = nx2_image_load(l, &img);
	if (rc)
		return rc;
	uint64_t s = nx2_elf_image(img)->seg[0].start;
	/* everything that can fail first, so a failure changes nothing */
	struct vma *head = NULL, *areas = image_areas(img, s + lo, s + hi);
	if (areas && r && r->start < img->map_base && !(head = new_vma(r->start, img->map_base, RESV, 0))) {
		img->refs = 1;
		while (areas) {
			struct vma *n = areas->next;
			vma_free(areas);
			areas = n;
		}
	}
	if (!areas) {
		nx2_image_free(img);
		return -NX2_ENOMEM;
	}
	if (r) {
		consume_resv(p, r, img->map_base, img->map_base + img->map_len, head);
		img->owns_va = 1;
	}
	insert_image(p, areas, &o);
	img->next = p->images;
	p->images = img;
	if (!p->jit_ok && strstr(img->path, "libLLVM")) {
		p->jit_ok = 1;
		NX2_LOGI(MEM, 3027, "pid %d: W^X JIT slabs enabled (%s)", p->pid, img->path);
	}
	if (strstr(img->path, "libjnidispatch") || strstr(img->path, "libffi")) {
		img->tramp = 1;
		p->has_tramp = 1;
		NX2_LOGI(MEM, 3101, "pid %d: static trampoline library loaded (%s)", p->pid, img->path);
	}
	if (!p->jit_area && strstr(img->path, "/libxul.so")) {
		p->jit_area = 1;
		NX2_LOGI(MEM, 3100, "pid %d: JavaScript code range enabled (%s)", p->pid, img->path);
	}
	return (long)s;
}

/* ---- libraries in place before they are asked for ----
 * bionic's dynamic linker reads all the libraries a program needs, level by
 * level, and then maps them in that order: for each a reservation, then its
 * segments into it. The order is always the same, since the one source of
 * chance in it is taken out (tools/disk/adapt.py), so the disk has it
 * as a list for every program (disk.py). When a program starts, its
 * libraries are made in advance, up to 16 in one mapping (nx2_bundle_map), and
 * each reservation gets the address where its library lies already. What does
 * not fit the list goes the ordinary way. */
#define LISTS "/vendor/etc/nx2_libraries.txt"
#define LINKER_ALIGN __atomic_load_n(&nx2_linker_align, __ATOMIC_ACQUIRE)
#define BUNDLE_MOST (24ULL << 20)

struct prep {
	int n, next;
	struct { struct nx2_image *img; uint64_t at, want; } e[];   /* img NULL: goes the ordinary way */
};

/* The file: "L <path>" for every library, then "P <program> <number> ...". */
static struct { char *text; char **lib; int nlib; struct { char *path, *libs; } *prog; int nprog; } lists;

static void lists_load(void)
{
	static struct nx2_mutex lock;
	static int done;
	struct lkl_stat st;
	nx2_mutex_lock(&lock);
	int fd = done ? -1 : (int)lkl_sys_openat(LKL_AT_FDCWD, LISTS, LKL_O_RDONLY | LKL_O_CLOEXEC, 0);
	if (fd >= 0) {
		done = 1;
		const uint64_t size = lkl_sys_fstat(fd, &st) ? 0 : (uint64_t)st.st_size;
		char *text = size && size < (8ULL << 20) ? malloc(size + 1) : NULL;
		if (text && nx2_lkl_pread_chunked(fd, text, size, 0) == (long)size) {
			text[size] = 0;
			int nl = 0, np = 0;
			for (char *c = text; *c; c = strchr(c, '\n') ? strchr(c, '\n') + 1 : c + strlen(c)) {
				nl += *c == 'L';
				np += *c == 'P';
			}
			lists.lib = calloc((size_t)nl + 1, sizeof(*lists.lib));
			lists.prog = calloc((size_t)np + 1, sizeof(*lists.prog));
			for (char *c = text, *end; lists.lib && lists.prog && *c; c = end) {
				end = strchr(c, '\n');
				if (end)
					*end++ = 0;
				else
					end = c + strlen(c);
				if (*c == 'L' && c[1])
					lists.lib[lists.nlib++] = c + 2;
				char *gap = *c == 'P' && c[1] ? strchr(c + 2, ' ') : NULL;
				if (gap) {
					*gap = 0;
					lists.prog[lists.nprog].path = c + 2;
					lists.prog[lists.nprog++].libs = gap + 1;
				}
			}
			lists.text = text;
			NX2_LOGI(MEM, 3090, "libraries in advance: %d programs, %d libraries", lists.nprog, lists.nlib);
		} else {
			free(text);
			NX2_LOGW(MEM, 3090, "%s: not read", LISTS);
		}
		lkl_sys_close(fd);
	}
	nx2_mutex_unlock(&lock);
}

static void prep_free(struct mm *m)
{
	struct prep *q = m->prep;
	m->prep = NULL;
	for (int i = 0; q && i < q->n; i++)
		nx2_image_free(q->e[i].img);
	free(q);
}

/* maps e[from, to) together; on failure they go the ordinary way */
static void prep_map(struct prep *q, const int *which, const uint64_t *at, int n, uint64_t len)
{
	struct nx2_image *img[NX2_BUNDLE_RANGES];
	if (n < 2) {            /* saves nothing */
		for (int i = 0; i < n; i++) {
			nx2_image_free(q->e[which[i]].img);
			q->e[which[i]].img = NULL;
		}
		return;
	}
	for (int i = 0; i < n; i++)
		img[i] = q->e[which[i]].img;
	/* the reservation of the last one reaches beyond it for a moment */
	if (nx2_bundle_map(img, at, n, len, 2 * LINKER_ALIGN)) {
		for (int i = 0; i < n; i++) {
			nx2_image_free(img[i]);
			q->e[which[i]].img = NULL;
		}
		return;
	}
	for (int i = 0; i < n; i++)
		q->e[which[i]].at = nx2_elf_image(img[i])->seg[0].start;
}

/* The program has just been mapped, by the only thread of the process. */
void nx2_mm_prepare_libraries(struct nx2_proc *p, int fd)
{
	struct origin o;
	if (!is_bionic(p))
		return;
	lists_load();
	origin_of(fd, &o);
	const char *l = NULL;
	for (int i = 0; i < lists.nprog && !l; i++)
		if (!strcmp(lists.prog[i].path, o.path))
			l = lists.prog[i].libs;
	/* numbers with one space between them; anything else means that the file
	 * is damaged, and the linker loads the libraries itself */
	int n = 0;
	for (const char *c = l; c && *c; n++) {
		char *end;
		const long k = strtol(c, &end, 10);
		if (end == c || k < 0 || k >= lists.nlib || (*end && (*end != ' ' || !end[1]))) {
			NX2_LOGW(MEM, 3092, "pid %d %s: its list of libraries is damaged", p->pid, o.path);
			return;
		}
		c = *end ? end + 1 : end;
	}
	/* with this check each part of an image changes its rights by itself, which a bundle cannot */
	const char *strict = getenv("NX2_STRICT_RELRO");
	struct prep *q = n && !(strict && *strict == '1') ? calloc(1, sizeof(*q) + (size_t)n * sizeof(q->e[0])) : NULL;
	if (!q)
		return;
	int ready = 0;
	uint64_t align = LINKER_ALIGN;
	for (char *c = (char *)l; *c;) {
		const char *path = lists.lib[strtol(c, &c, 10)];
		if (*c)
			c++;
		const int i = q->n++;
		int f = (int)lkl_sys_openat(LKL_AT_FDCWD, path, LKL_O_RDONLY | LKL_O_CLOEXEC, 0);
		struct nx2_elf e;
		if (f < 0 || !nx2_elf_probe(f, 0, &e)) {
			NX2_LOGW(MEM, 3092, "pid %d %s: %s is in the list, but not on the disk", p->pid, o.path, path);
			if (f >= 0)
				lkl_sys_close(f);
			break;          /* the linker's order is another one then */
		}
		const uint64_t span = e.hi - e.lo;
		q->e[i].want = UP(span, align) + align - PAGE;
		struct nx2_image *img = NULL;
		const struct nx2_elf_load load = { .fd = f, .path = path, .may_share = 1, .build = 1 };
		if (span <= BUNDLE_MOST && !nx2_image_load(&load, &img) && !img->file_ino) {
			nx2_image_free(img);
			img = NULL;
		}
		lkl_sys_close(f);
		q->e[i].img = img;
		ready += img != NULL;
	}
	/* Where they lie does not matter to the linker, it is told each place. So first come all that may
	 * lie close together, then those that need their pieces of 256 KiB for themselves (image.h). Each
	 * group begins a mapping: for a moment the linker's reservation reaches a little beyond a library,
	 * and what lies there must be one that comes later in the list. */
	int which[NX2_BUNDLE_RANGES], in = 0, ranges = 0, last = 0, maps = 0;
	uint64_t at[NX2_BUNDLE_RANGES], len = 0;
	for (int checked = 0; checked < 2; checked++) {
		const uint64_t step = checked && align < NX2_CFI_PIECE ? NX2_CFI_PIECE : align;
		for (int i = 0; i <= q->n; i++) {
			struct nx2_image *img = i < q->n ? q->e[i].img : NULL;
			if (i < q->n && (!img || nx2_elf_image(img)->checked != checked))
				continue;
			int then = last, more = img ? nx2_bundle_ranges(img, &then) : 0;
			/* the first page of the object where the linker wants it */
			uint64_t start = img ? UP(len + img->pre, step) - img->pre : 0;
			if (in && (!img || in == NX2_BUNDLE_RANGES || ranges + more > NX2_BUNDLE_RANGES || start + img->map_len > BUNDLE_MOST)) {
				prep_map(q, which, at, in, UP(len, PAGE));
				maps++;
				in = ranges = last = then = 0;
				len = 0;
				more = img ? nx2_bundle_ranges(img, &then) : 0;
				start = img ? UP(img->pre, step) - img->pre : 0;
			}
			if (!img)
				break;
			which[in] = i;
			at[in++] = start;
			ranges += more;
			last = then;
			len = start + img->map_len;
		}
	}
	NX2_LOGI(MEM, 3091, "pid %d %s: %d of %d libraries in advance, %d mappings", p->pid, o.path, ready, q->n, maps);
	struct mm *m = mm_of(p);
	if (!m) {
		for (int i = 0; i < q->n; i++)
			nx2_image_free(q->e[i].img);
		free(q);
		return;
	}
	prep_free(m);
	m->prep = q;
}

/* The next reservation of the linker, if it is what the list says. Lock held. */
static struct vma *prep_next(struct nx2_proc *p, uint64_t len)
{
	struct mm *m = mm_of(p);
	struct prep *q = m ? m->prep : NULL;
	/* The linker asks for other room in between, so another size only means
	 * "not this one". Nobody else asks without MAP_NORESERVE for a multiple of
	 * the alignment and that much less a page; if somebody did, the library or he would be
	 * refused (3093, 3094), and nothing be overwritten. */
	if (!q || q->next >= q->n || q->e[q->next].want != len)
		return NULL;
	const int i = q->next++;
	if (!q->e[i].img)
		return NULL;
	struct vma *v = new_vma(q->e[i].at, q->e[i].at + len, RESV, 0);
	if (!v)
		return NULL;
	v->va_lo = v->va_hi = 0;
	v->lent = 1;
	v->ready = q->e[i].img;
	q->e[i].img = NULL;
	return v;
}

/* The linker maps the first segment of what lies there. 0, or -1: it is not
 * that library. */
static int prep_take(struct nx2_proc *p, struct vma *r, int fd, uint64_t first, uint64_t lo, uint64_t hi)
{
	struct nx2_image *img = r->ready;
	const struct nx2_elf_image *x = nx2_elf_image(img);
	const uint64_t s = x->seg[0].start;
	struct origin o;
	origin_of(fd, &o);
	if (first != s || r->start != s || r->end != x->seg[x->nseg - 1].end || o.dev != img->file_dev || o.ino != img->file_ino) {
		NX2_LOGE(MEM, 3094, "pid %d: %s is mapped at %#llx, where %s was expected", p->pid, o.path, (unsigned long long)first, img->path);
		return -1;
	}
	struct vma *areas = image_areas(img, s + lo, s + hi);
	if (!areas)
		return -1;
	r->ready = NULL;
	unlink_vma(p, r);
	vma_free(r);
	insert_image(p, areas, &o);
	img->next = p->images;
	p->images = img;
	return 0;
}

/* An ELF object starts at off or at the beginning of the file. 1: e and *seg
 * say which segment lies at off, 0: none does. */
static int elf_at(int fd, uint64_t off, uint64_t raw, int prot, struct nx2_elf *e, int *seg)
{
	for (int k = 0; k < (off ? 2 : 1); k++) {
		if (!nx2_elf_probe(fd, k ? 0 : off, e))
			continue;
		for (int i = 0; i < e->nseg; i++)
			if (e->seg[i].off == off && e->seg[i].prot == prot && e->seg[i].bytes &&
			    (UP(raw, PAGE) == e->seg[i].file_end - e->seg[i].start || (!i && UP(raw, PAGE) >= e->hi - e->lo))) {
				*seg = i;
				return 1;
			}
	}
	return 0;
}

/* ---- cross-process shared immutable OAT ELF (WP23 step 7: boot.oat) ----
 * Mapped once via nx2_image_load() and referenced by every Java process at the
 * same address without touching rt/elf/image.c. Lifetime is owned by se->refs;
 * se->img->refs stays 1 and se->img is never linked into any p->images list. */
static void se_put(struct shared_elf *se)
{
	struct nx2_image *drop = NULL;
	nx2_mutex_lock(&se_lock);
	if (--se->refs == 0) {
		for (struct shared_elf **pp = &shared_elfs; *pp; pp = &(*pp)->next)
			if (*pp == se) {
				*pp = se->next;
				break;
			}
		drop = se->img;
		free(se);
	}
	nx2_mutex_unlock(&se_lock);
	if (drop)
		nx2_image_free(drop);
}

static int mem_contains(const uint8_t *hay, size_t hlen, const char *needle, size_t nlen)
{
	if (!nlen || hlen < nlen)
		return 0;
	for (size_t i = 0; i + nlen <= hlen; i++)
		if (hay[i] == (uint8_t)needle[0] && !memcmp(hay + i, needle, nlen))
			return 1;
	return 0;
}

static int is_shared_oat_elf(int fd, const struct nx2_elf *e)
{
	for (int i = 0; i < e->nseg; i++)
		if (e->seg[i].bytes && (e->seg[i].prot & L_PROT_WRITE))
			return 0;
	uint8_t buf[16384];
	long n = nx2_lkl_pread_chunked(fd, (char *)buf, sizeof(buf), e->base);
	if (n < 256)
		return 0;
	static const char oat_magic[] = "oat\n";
	static const char sbo_key[] = "shared-boot-oat\0true";
	return mem_contains(buf, (size_t)n, oat_magic, sizeof(oat_magic) - 1) &&
	       mem_contains(buf, (size_t)n, sbo_key, sizeof(sbo_key) - 1);
}

static struct vma *shared_image_areas(struct shared_elf *se, uint64_t lo, uint64_t hi, int *count)
{
	struct nx2_image *img = se->img;
	struct nx2_elf_image *x = nx2_elf_image(img);
	struct vma *first = NULL, **tail = &first;
	uint64_t at = x->seg[0].start;
	int n = 0;
	for (int i = 0; i < x->nseg; i++) {
		const struct nx2_seg *s = &x->seg[i];
		const struct { uint64_t start, end; int prot; } part[3] = {
			{ at, s->start, 0 }, { s->start, s->file_end, s->prot }, { s->file_end, s->end, s->prot },
		};
		for (int k = 0; k < 3; k++) {
			uint64_t from = part[k].start > at ? part[k].start : at;
			if (from >= part[k].end)
				continue;
			struct vma *v = *tail = new_vma(from, part[k].end, NX2_VMA_IMAGE, part[k].prot);
			if (!v) {
				while (first) {
					v = first->next;
					vma_free(first);
					first = v;
				}
				return NULL;
			}
			v->img = img;
			v->se = se;
			v->waits = !k || from < lo || part[k].end > hi;
			if (v->waits)
				v->prot = 0;
			tail = &v->next;
			at = part[k].end;
			n++;
		}
	}
	*count = n;
	return first;
}

static long map_shared_elf(struct nx2_proc *p, int fd, const struct nx2_elf *e, uint64_t s0_len)
{
	struct nx2_file_key key;
	if (!nx2_file_key(fd, &key))
		return 1;
	struct origin o;
	origin_of(fd, &o);

	nx2_mutex_lock(&se_lock);
	struct shared_elf *se = shared_elfs;
	while (se && memcmp(&se->key, &key, sizeof(key)))
		se = se->next;
	if (se) {
		se->refs++;
		while (!se->state) {
			nx2_mutex_unlock(&se_lock);
			nx2p_fiber_sleep(1000000);
			nx2_mutex_lock(&se_lock);
		}
		int usable = se->state > 0 && se->img != NULL;
		if (usable) {
			uint64_t lo = se->img->lo, hi = se->img->hi;
			for (struct vma *v = (struct vma *)p->vmas; v && usable; v = v->next)
				usable = v->start >= hi || v->end <= lo;
		}
		nx2_mutex_unlock(&se_lock);
		if (!usable) {
			se_put(se);
			return 1;
		}
		NX2_LOGI(MEM, 3083, "pid %d: shared ELF hit %s at %#llx (%llu KiB)", p->pid, o.path,
			 (unsigned long long)se->img->lo, (unsigned long long)(se->img->map_len >> 10));
		nx2_mm_report_shared();
	} else {
		se = calloc(1, sizeof(*se));
		if (!se) {
			nx2_mutex_unlock(&se_lock);
			return -NX2_ENOMEM;
		}
		se->key = key;
		se->refs = 1;
		se->next = shared_elfs;
		shared_elfs = se;
		nx2_mutex_unlock(&se_lock);

		struct nx2_elf_load l = { .fd = fd, .base = e->base, .path = o.path, .existing = NULL, .may_share = 0 };
		struct nx2_image *img = NULL;
		long rc = nx2_image_load(&l, &img);
		nx2_mutex_lock(&se_lock);
		se->img = rc ? NULL : img;
		se->state = rc ? -1 : 1;
		nx2_mutex_unlock(&se_lock);
		if (rc) {
			se_put(se);
			return rc;
		}
		NX2_LOGI(MEM, 3083, "pid %d: shared ELF loaded %s at %#llx (%llu KiB)", p->pid, o.path,
			 (unsigned long long)img->lo, (unsigned long long)(img->map_len >> 10));
	}

	uint64_t s = nx2_elf_image(se->img)->seg[0].start;
	int n = 0;
	struct vma *areas = shared_image_areas(se, s, s + s0_len, &n);
	if (!areas || n <= 0) {
		se_put(se);
		return -NX2_ENOMEM;
	}
	if (n > 1) {
		nx2_mutex_lock(&se_lock);
		se->refs += n - 1;
		nx2_mutex_unlock(&se_lock);
	}
	insert_image(p, areas, &o);
	return (long)s;
}

/* mmap() of a file, private. Is it a dynamic linker that loads an object?
 * 1: no. r: the reservation the fixed address lies in. */
static long map_elf(struct nx2_proc *p, int fd, uint64_t addr, uint64_t raw, int prot, uint64_t off, struct vma *r)
{
	struct nx2_elf e;
	int i;
	if (!elf_at(fd, off, raw, prot, &e, &i))
		return 1;
	const uint64_t span = e.hi - e.lo;
	const struct nx2_seg *s = &e.seg[i];
	/* The Java runtime rounds the size up to 16 KiB (kElfSegmentAlignment). It
	 * once had to be exact here: that held by chance until the file changed, and
	 * then every program ran without its translated code. The few pages behind
	 * stay empty, nothing else is ever put there (images begin at 64 KiB). */
	if (!r && !i && !off && prot == L_PROT_READ && UP(raw, PAGE) >= span && UP(raw, PAGE) - span < IMAGE_GRAIN && is_shared_oat_elf(fd, &e)) {
		long sr = map_shared_elf(p, fd, &e, s->file_end - e.lo);
		if (sr != 1)
			return sr;
	}
	/* the whole length at once, as glibc does it. Not just any program that
	 * reads a file through a mapping: the length is that of the object in
	 * memory to the byte, which is not that of the file. */
	int whole = !i && (raw == e.bytes || UP(raw, PAGE) != s->file_end - s->start) &&
		    (prot & L_PROT_EXEC || raw == e.bytes || (raw == span && !is_bionic(p)));
	if (!r)
		return whole ? map_image(p, &(struct nx2_elf_load){ .fd = fd, .base = e.base }, NULL, 0, s->file_end - e.lo) : 1;
	if (!whole && UP(raw, PAGE) != s->file_end - s->start)
		return 1;
	uint64_t first = addr - (s->start - e.lo);
	if (r->kind != RESV || addr < s->start - e.lo || first < r->start || first > r->end || span > r->end - first) {
		if (prot & L_PROT_EXEC)
			NX2_LOGW(MEM, 3020, "ELF object at fixed %#llx outside a reservation", (unsigned long long)addr);
		return prot & L_PROT_EXEC ? -NX2_ENOMEM : 1;
	}
	if (r->ready)
		return prep_take(p, r, fd, first, s->start - e.lo, s->file_end - e.lo) ? -NX2_ENOMEM : (long)addr;
	struct nx2_elf_load l = { .fd = fd, .base = e.base, .fixed = first };
	/* Address space beside the object for the veneers. bionic has cut off
	 * what it does not need by now: what is still visible belongs to the
	 * next library or is meant to stay empty. glibc cuts later. */
	int all = !is_bionic(p);
	l.room_before = all || first == r->start ? first - r->va_lo : 0;
	l.room_behind = all || first + span == r->end ? r->va_hi - (first + span) : 0;
	long ret = map_image(p, &l, r, s->start - e.lo, s->file_end - e.lo);
	return ret < 0 ? ret : (long)addr;
}

/* mmap(MAP_FIXED) of a segment whose image is there already. 1: it is
 * something else. v: the area at addr. */
static long image_segment(struct nx2_proc *p, struct vma *v, uint64_t addr, uint64_t len, int prot, int fd, uint64_t off)
{
	struct nx2_elf_image *x = nx2_elf_image(v->img);
	const struct nx2_seg *s = NULL;
	for (int i = 0; i < x->nseg && !s; i++)
		if (x->seg[i].start == addr && x->seg[i].off == off && x->seg[i].prot == prot && len == x->seg[i].file_end - addr)
			s = &x->seg[i];
	struct origin o;
	if (!s)
		return 1;
	origin_of(fd, &o);
	if (o.dev != v->img->file_dev || o.ino != v->img->file_ino)
		return 1;
	/* What the program could not write to is still what the file says. */
	uint64_t at = addr;
	for (struct vma *q = v; at < addr + len; at = q->end, q = q->next)
		if (!q || q->start != at || q->img != v->img || q->changed || (!q->waits && (prot & L_PROT_WRITE)))
			return 1;
	for (struct vma *q = v; q && q->start < addr + len; q = q->next) {
		q->waits = 0;
		q->prot = prot;
	}
	name_file(p, addr, addr + len, off, &o);
	return (long)addr;
}

/* Nothing of the image is mapped any more, the program keeps the addresses
 * (bionic unloads that way what it had loaded into somebody's reservation):
 * the memory goes back, the areas are a plain reservation again. */
static void image_release(struct nx2_proc *p, struct nx2_image *img)
{
	const uint64_t lo = img->map_base, hi = lo + img->map_len;
	struct vma *areas = NULL, **tail = &areas;
	for (struct vma *v = (struct vma *)p->vmas; v; v = v->next)
		if (v->kind == NX2_VMA_IMAGE && v->img == img && !v->waits)
			return;
	if (p->borrowed_by || img->shared || !img->owns_va)
		return;
	for (struct vma **pp = (struct vma **)&p->vmas; *pp;) {
		struct vma *v = *pp;
		if (v->kind != NX2_VMA_IMAGE || v->img != img) {
			pp = &v->next;
			continue;
		}
		*pp = v->next;
		v->next = NULL;
		v->in = 0;
		*tail = v;
		tail = &v->next;
	}
	/* The addresses of the veneers beside it go with the outer areas, those
	 * of parts that are unmapped are free. */
	img->owns_va = 0;
	img->refs = 1;
	image_put(p, img);
	for (struct vma *v = areas, *next, *prev = NULL; v; prev = v, v = next) {
		next = v->next;
		v->kind = RESV;
		v->img = NULL;
		v->waits = v->changed = 0;
		v->prot = 0;
		if (!prev)
			v->va_lo = lo;
		else if (prev->end < v->start)
			nx2_va_free(NX2_VA_IMAGE, prev->end, v->start - prev->end);
		if (prev)
			v->va_lo = v->start;
		v->va_hi = next ? v->end : hi;
	}
	while (areas) {
		struct vma *v = areas;
		areas = v->next;
		link_vma(p, v);
	}
	for (struct vma *v = (struct vma *)p->vmas; v; v = v->next)
		while (v->kind == RESV && v->start >= lo && v->end <= hi && v->next) {
			struct vma *n = v->next;
			resv_join(v);
			if (v->next == n)
				break;
		}
}

/* W^X JIT slab allocation in IMAGE_WINDOW: allocated RW via nx2h_image_map
 * and promoted strictly to RX on mprotect(PROT_READ|PROT_EXEC) without ever
 * creating an RWX mapping (kaiHEN RO MapJitImage compliant). Lies as near
 * to hint as there is room, if that is not 0. Lock held. */
static uint64_t jit_alloc_vma(struct nx2_proc *p, uint64_t len, uint64_t hint)
{
	size_t npages = (size_t)(len / PAGE);
	uint8_t *pp = malloc(npages ? npages : 1);
	if (!pp)
		return 0;
	memset(pp, L_PROT_READ | L_PROT_WRITE, npages ? npages : 1);
	uint64_t a = hint ? nx2_va_near(NX2_VA_IMAGE, hint, len) : nx2_va_alloc(NX2_VA_IMAGE, len, PAGE, 0);
	if (!a) {
		free(pp);
		return 0;
	}
	void *st = nx2h_stage_alloc(len);
	if (!st) {
		nx2_va_free(NX2_VA_IMAGE, a, len);
		free(pp);
		return 0;
	}
	memset(st, 0, len);
	struct nx2h_range r = { 0, len, NX2H_PROT_R | NX2H_PROT_W };
	if (nx2h_image_map(a, st, len, &r, 1)) {
		nx2h_stage_free(st, len);
		nx2_va_free(NX2_VA_IMAGE, a, len);
		free(pp);
		return 0;
	}
	struct vma *v = new_vma(a, a + len, WDATA_JIT, L_PROT_READ | L_PROT_WRITE);
	if (!v) {
		if (!nx2h_image_unmap(a, st, len)) {
			nx2h_stage_free(st, len);
			nx2_va_free(NX2_VA_IMAGE, a, len);
		}
		free(pp);
		return 0;
	}
	v->stage = st;
	v->jit_prot = pp;
	insert(p, v);
	p->jit_maps++;
	return a;
}

static int jit_hprot(int lprot)
{
	if (lprot & L_PROT_EXEC)
		return NX2H_PROT_R | NX2H_PROT_X;
	if (lprot & L_PROT_WRITE)
		return NX2H_PROT_R | NX2H_PROT_W;
	if (lprot & L_PROT_READ)
		return NX2H_PROT_R;
	return NX2H_PROT_NONE;
}

static int jit_build_ranges(const uint8_t *pp, size_t npages, struct nx2h_range *out, size_t cap)
{
	int nr = 0;
	size_t i = 0;
	while (i < npages) {
		int hp = jit_hprot(pp[i]);
		size_t j = i + 1;
		while (j < npages && jit_hprot(pp[j]) == hp)
			j++;
		if ((size_t)nr >= cap)
			return -1;
		out[nr++] = (struct nx2h_range){ (uint64_t)i * PAGE, (uint64_t)(j - i) * PAGE, hp };
		i = j;
	}
	return nr;
}

static long jit_protect_vma(struct nx2_proc *p, struct vma *v, uint64_t a, uint64_t e, int prot)
{
	if ((prot & L_PROT_WRITE) && (prot & L_PROT_EXEC)) {
		NX2_LOGW(MEM, 3028, "pid %d: W^X JIT refused RWX mprotect at %#llx", p->pid, (unsigned long long)a);
		return -NX2_EACCES;
	}
	uint64_t len = v->end - v->start;
	size_t npages = (size_t)(len / PAGE);
	size_t p0 = (size_t)((a - v->start) / PAGE);
	size_t p1 = (size_t)((e - v->start) / PAGE);
	if (!v->jit_prot || p1 > npages)
		return -NX2_EINVAL;
	int changed = 0;
	for (size_t i = p0; i < p1; i++) {
		if (v->jit_prot[i] != (uint8_t)prot) {
			changed = 1;
			break;
		}
	}
	if (!changed)
		return 0;
	/* At most 16 pages for SpiderMonkey and 64 for other JIT slabs.
	 * Avoid two allocations under the process lock on every RW/RX flip. */
	_Static_assert(JIT_UNIT <= NX2_JIT_MAX_ALLOC, "JIT scratch too small");
	uint8_t next_pp[NX2_JIT_MAX_ALLOC / PAGE];
	struct nx2h_range rr[NX2_JIT_MAX_ALLOC / PAGE];
	if (npages > sizeof(next_pp))
		return -NX2_EINVAL;
	memcpy(next_pp, v->jit_prot, npages);
	for (size_t i = p0; i < p1; i++)
		next_pp[i] = (uint8_t)prot;
	int nr = jit_build_ranges(next_pp, npages, rr, npages);
	if (nr <= 0 || nx2h_image_unmap(v->start, v->stage, len))
		return -NX2_ENOMEM;
	/* This loop only reports diagnostics. Once full, do not keep the
	 * unit unmapped to construct messages that can no longer be logged.
	 * The mandatory W^X check above and the SVC scan below are separate.
	 * The engine keeps tables between its code. Read as instructions, their
	 * words are often ones for the kernel or a debugger; no program contains
	 * those, and they are not reported (60 false alarms in 12 sessions). Nor
	 * is a system call with a number in it: Linux knows only svc #0. */
	static _Atomic int told;
	if ((prot & L_PROT_EXEC) && v->jit_area && atomic_load_explicit(&told, memory_order_relaxed) < 40) {
		const uint32_t *w = (const uint32_t *)((uint8_t *)v->stage + (a - v->start));
		for (size_t i = 0; i < (e - a) / 4; i++) {
			struct nx2_site site;
			uint32_t insn = w[i];
			int kind = nx2_classify(&insn, &site);
			if ((kind == NX2_SITE_SVC && w[i] == 0xd4000001) || kind == NX2_SITE_INPLACE ||
			    (kind == NX2_SITE_MRS_EMU && ((w[i] >> 16) & 0xf) == 0xb)) {   /* a register for programs */
				if (atomic_fetch_add(&told, 1) >= 40)
					break;
				NX2_LOGW(MEM, 3083, "pid %d: generated code at %#llx: %08x (kind %d)", p->pid,
					 (unsigned long long)(a + i * 4), w[i], kind);
			}
		}
	}
	if ((prot & L_PROT_EXEC) && !v->jit_area) {
		/* Only the one Linux knows: between the code are numbers, and one
		 * in 65536 looks like a system call with some number in it. */
		const uint32_t *w = (const uint32_t *)((uint8_t *)v->stage + (a - v->start));
		int svc = 0;
		for (size_t i = 0; i < (e - a) / 4; i++)
			svc += w[i] == 0xd4000001;
		if (svc) {
			NX2_LOGW(MEM, 3029, "pid %d: JIT page at %#llx contains %d SVC instruction(s), refused",
				 p->pid, (unsigned long long)a, svc);
			int old_nr = jit_build_ranges(v->jit_prot, npages, rr, npages);
			if (old_nr > 0)
				nx2h_image_map(v->start, v->stage, len, rr, old_nr);
			return -NX2_EACCES;
		}
	}
	if (nx2h_image_map(v->start, v->stage, len, rr, nr)) {
		int old_nr = jit_build_ranges(v->jit_prot, npages, rr, npages);
		if (old_nr > 0)
			nx2h_image_map(v->start, v->stage, len, rr, old_nr);
		return -NX2_ENOMEM;
	}
	memcpy(v->jit_prot, next_pp, npages);
	if (p0 == 0 && p1 == npages)
		v->prot = prot;
	return 0;
}

/* ---- the code range of a JavaScript engine (SpiderMonkey) ----
 * It reserves the range once (PROT_NONE), makes units of 64 KiB executable
 * in it (mmap MAP_FIXED, PROT_READ | PROT_EXEC) and turns single pages of
 * them writable and back (mprotect), never both at once. kaiHEN's RO can do
 * that: each unit is a mapping of its own, made anew with the pages' rights
 * at every change (about 100 us on the console). For that moment it is away.
 * The engine gives a unit to one runtime only, and the thread that changes
 * its code is the one that runs it; no other unit is touched.
 *
 * The memory behind a unit is never aligned like its address. The kernel
 * would otherwise make one entry of 16 pages or 2 MiB and take it apart at
 * the next change, with the neighbours' code away as well: another thread
 * running that faults, and a fault ends the host program (found by Firefox
 * Ounce, gx/host_nx.c).
 *
 * For Firefox, and for programs that ask for it with NX2_JIT=1. Firefox has
 * it whatever its settings say: refused the memory for its code, it ends
 * itself by writing to address 0, and that ends the host program. */
static _Atomic int jit_units;

void nx2_mm_set_program(struct nx2_proc *p, const char *path, char *const *envp)
{
	const char *base = strrchr(path, '/');
	const char *name = base ? base + 1 : path;
	p->jit_area = !strcmp(name, "firefox") || !strcmp(name, "librewolf") || !strcmp(name, "librewolf-bin");
	for (; envp && *envp; envp++)
		if (!strcmp(*envp, "NX2_JIT=1"))
			p->jit_area = 1;
}

static void jit_unit_free(void *block) { nx2h_stage_free(block, JIT_UNIT + PAGE); }

/* Makes the unit at a, inside the reservation r. Lock held. */
static long jit_unit_map(struct nx2_proc *p, struct vma *r, uint64_t a, int prot)
{
	size_t np = JIT_UNIT / PAGE;
	if (atomic_fetch_add(&jit_units, 1) >= JIT_UNITS_MAX) {
		static _Atomic int said;
		if (!atomic_exchange(&said, 1))
			NX2_LOGW(MEM, 3080, "pid %d: no more code for JavaScript, %d units are in use", p->pid, JIT_UNITS_MAX);
		atomic_fetch_sub(&jit_units, 1);
		return -NX2_ENOMEM;
	}
	struct vma *head = NULL, *v = new_vma(a, a + JIT_UNIT, WDATA_JIT, prot);
	uint8_t *pp = malloc(np), *block = nx2h_stage_alloc(JIT_UNIT + PAGE);
	if (!v || !pp || !block || (r->start < a && !(head = new_vma(r->start, a, RESV, 0))))
		goto fail;
	uint8_t *st = block + (((uint64_t)block - a) % JIT_UNIT ? 0 : PAGE);
	memset(st, 0, JIT_UNIT);
	memset(pp, prot, np);
	struct nx2h_range range = { 0, JIT_UNIT, jit_hprot(prot) };
	if (nx2h_image_map(a, st, JIT_UNIT, &range, 1))
		goto fail;
	if (head)
		head->jit_area = 1;
	if (!r->jit_area)
		NX2_LOGI(MEM, 3081, "pid %d: code range of a JavaScript engine, %llu MiB", p->pid,
			 (unsigned long long)((r->end - r->start) >> 20));
	r->jit_area = 1;
	consume_resv(p, r, a, a + JIT_UNIT, head);
	v->stage = st;
	v->stage_block = block;
	v->jit_prot = pp;
	v->jit_area = 1;
	insert(p, v);
	return 0;
fail:
	atomic_fetch_sub(&jit_units, 1);
	vma_free(v);
	free(pp);
	vma_free(head);
	if (block)
		jit_unit_free(block);
	return -NX2_ENOMEM;
}

/* The unit v is a piece of its reservation again. Lock held. */
static long jit_unit_unmap(struct nx2_proc *p, struct vma *v)
{
	if (nx2h_image_unmap(v->start, v->stage, JIT_UNIT))
		return -NX2_ENOMEM;
	atomic_fetch_sub(&jit_units, 1);
	jit_unit_free(v->stage_block);
	free(v->jit_prot);
	v->stage = v->stage_block = NULL;
	v->jit_prot = NULL;
	v->kind = RESV;
	v->prot = 0;
	struct vma *n = v->next;
	if (n && n->kind == RESV && n->jit_area && n->start == v->end && n->va_lo == v->end) {
		v->end = n->end;
		v->va_hi = n->va_hi;
		v->next = n->next;
		vma_free(n);
	}
	for (struct vma *b = (struct vma *)p->vmas; b && b != v; b = b->next)
		if (b->next == v && b->kind == RESV && b->jit_area && b->end == v->start && b->va_hi == v->start) {
			b->end = v->end;
			b->va_hi = v->va_hi;
			b->next = v->next;
			vma_free(v);
			break;
		}
	return 0;
}

/* mmap MAP_FIXED of anonymous memory: new contents and rights for units of a
 * code range. 1: this is no code range. Lock held. */
static long jit_area_mmap(struct nx2_proc *p, uint64_t addr, uint64_t len, int prot)
{
	if (addr % JIT_UNIT || len % JIT_UNIT)
		return 1;
	for (uint64_t a = addr; a < addr + len; a += JIT_UNIT) {
		struct vma *v = find(p, a);
		if (!v || a + JIT_UNIT > v->end || !(v->kind == RESV || (v->kind == WDATA_JIT && v->jit_area)) ||
		    (!v->jit_area && !(prot & L_PROT_EXEC)))
			return 1;
	}
	if ((prot & L_PROT_WRITE) && (prot & L_PROT_EXEC)) {
		NX2_LOGW(MEM, 3082, "pid %d: memory both writable and executable refused", p->pid);
		return -NX2_EACCES;
	}
	for (uint64_t a = addr; a < addr + len; a += JIT_UNIT) {
		struct vma *v = find(p, a);
		long r = v->kind == WDATA_JIT ? jit_unit_unmap(p, v) : 0;
		if (!r && prot)
			r = jit_unit_map(p, find(p, a), a, prot);
		if (r)
			return r;
	}
	return (long)addr;
}

/* The contents of a private file mapping: from the file, unless the file
 * is mapped shared somewhere - then that object holds the current data (a
 * compositor writes a keymap or a memfd through MAP_SHARED; the client
 * maps it MAP_PRIVATE). */
static long priv_read(int fd, char *dst, uint64_t len, uint64_t off)
{
	struct lkl_stat st;
	int some = 0;
	nx2_mm_settle(fd);
	if (lkl_sys_fstat(fd, &st))
		return nx2_lkl_pread_chunked(fd, dst, len, off);
	nx2_mutex_lock(&sh_lock);
	for (const struct shobj *o = shobjs; o; o = o->next) {
		if (o->loading || o->dev != st.st_dev || o->ino != st.st_ino || o->base >= off + len || off >= o->base + o->cap)
			continue;
		if (o->base <= off && off + len <= o->base + o->cap) {   /* all of it, as nearly always */
			memcpy(dst, (const char *)o->addr + (off - o->base), len);
			nx2_mutex_unlock(&sh_lock);
			return (long)len;
		}
		some = 1;
	}
	nx2_mutex_unlock(&sh_lock);
	long got = nx2_lkl_pread_chunked(fd, dst, len, off);
	if (!some || got < 0)
		return got;
	memset(dst + got, 0, len - (uint64_t)got);
	nx2_mutex_lock(&sh_lock);
	for (const struct shobj *o = shobjs; o; o = o->next) {
		if (o->loading || o->dev != st.st_dev || o->ino != st.st_ino || o->base >= off + len || off >= o->base + o->cap)
			continue;
		const uint64_t from = o->base > off ? o->base : off, end = o->base + o->cap, to = end < off + len ? end : off + len;
		memcpy(dst + (from - off), (const char *)o->addr + (from - o->base), to - from);
		if ((long)(to - off) > got)
			got = (long)(to - off);
	}
	nx2_mutex_unlock(&sh_lock);
	return got;
}

/* Read-only system/boot paths whose private mappings (>= 1 MiB) are immutable
 * and safe to share across processes in the single address space. Of what the user
 * has installed nothing is changed in place either: a new version comes into a new
 * folder. The browser's page program had its own copy of 97 MiB (run 0055). */
static int ro_common_path(const char *path, long n)
{
	static const char *const pfx[] = {
		"/usr/", "/system/", "/apex/", "/product/", "/system_ext/", "/vendor/", "/data/boot/", "/data/app/"
	};
	for (size_t i = 0; i < sizeof(pfx) / sizeof(pfx[0]); i++) {
		size_t pl = strlen(pfx[i]);
		if (n >= (long)pl && !memcmp(path, pfx[i], pl))
			return 1;
	}
	return 0;
}

/* The kernel's cache need not keep a second copy of [off, off + len) */
void nx2_cache_forget(int fd, uint64_t off, uint64_t len)
{
	long r = lkl_syscall(223 /* fadvise64 */, (long[6]){ fd, (long)off, (long)len, 4 /* POSIX_FADV_DONTNEED */, 0, 0 });
	if (r)
		NX2_LOGD(MEM, 3096, "the cache keeps %llu KiB of descriptor %d (%ld)", (unsigned long long)(len >> 10), fd, r);
}

/* Files of which every program uses the one copy that is here, and the system
 * server uses them until the end: classes, fonts, tables of characters. What the
 * kernel had read for them stayed as well, a quarter of a GiB. */
static int stays_for_good(const char *path, long n)
{
	static const char *const pfx[] = { "/system/framework/", "/system/fonts/", "/apex/com.android.i18n/", "/apex/com.android.art/" };
	for (size_t i = 0; i < sizeof(pfx) / sizeof(pfx[0]); i++)
		if (n >= (long)strlen(pfx[i]) && !memcmp(path, pfx[i], strlen(pfx[i])))
			return 1;
	return 0;
}

/* Reading what a new mapping shows can take seconds when many programs start at once, and the system server stood
 * still for 1.4 s because one of its threads looked into a file of 18 MB. Until the area is in the list nobody else
 * knows it, so the program's other threads may map meanwhile, as on Linux, where only the pages that are used are read.
 * Whoever has the lock twice keeps it. A fork waits for the call to end in any case (nx2_quiesce). */
static long read_aside(struct nx2_proc *p, int fd, char *dst, uint64_t len, uint64_t off)
{
	nx2_mutex_unlock(plock(p));
	long r = priv_read(fd, dst, len, off);
	nx2_mutex_lock(plock(p));
	return r;
}

/* Reads a file for everybody; r is in the list, and who else wants it waits for its state. No lock is held. */
static void ro_load(struct nx2_proc *p, struct rofile *r, int fd, uint64_t want, int for_good)
{
	int ok = !nx2h_data_map_private(&r->addr, r->len, p->pid);
	if (ok && (priv_read(fd, (char *)r->addr, r->len, r->off) != (long)want ||
		   nx2h_data_protect(r->addr, r->len, NX2H_PROT_R))) {
		nx2h_data_unmap(r->addr, r->len);
		ok = 0;
	}
	if (ok && want >= 1 << 20 && for_good)
		nx2_cache_forget(fd, r->off, want);
	nx2_mutex_lock(&ro_lock);
	r->state = ok ? 1 : -1;
	nx2_mutex_unlock(&ro_lock);
}

/* The shared copy of [off, off + len) of the file, or NULL: map it privately. The lock of p is held, but not while
 * the file is read. */
static struct rofile *ro_get(struct nx2_proc *p, int fd, uint64_t off, uint64_t len)
{
	struct nx2_file_key key;
	char procp[40], dir[32];
	snprintf(procp, sizeof(procp), "/proc/self/fd/%d", fd);
	long rl = lkl_sys_readlink(procp, dir, sizeof(dir));
	if (rl <= 0 || !ro_common_path(dir, rl) || !nx2_file_key(fd, &key) || off >= key.size)
		return NULL;
	nx2_mutex_lock(&ro_lock);
	struct rofile *r = rofiles;
	while (r && (r->off != off || r->len != len || memcmp(&r->key, &key, sizeof(key))))
		r = r->next;
	const int mine = !r;
	if (r) {
		r->refs++;
	} else if ((r = calloc(1, sizeof(*r)))) {
		*r = (struct rofile){ .key = key, .off = off, .len = len, .refs = 1, .next = rofiles };
		rofiles = r;
	}
	const int there = r && r->state;
	nx2_mutex_unlock(&ro_lock);
	if (!r)
		return NULL;
	if (!there) {
		nx2_mutex_unlock(plock(p));
		if (mine)
			ro_load(p, r, fd, key.size - off < len ? key.size - off : len, stays_for_good(dir, rl));
		for (int state = 0; !state;) {
			nx2_mutex_lock(&ro_lock);
			state = r->state;
			nx2_mutex_unlock(&ro_lock);
			if (!state)
				nx2p_fiber_sleep(1000000);
		}
		nx2_mutex_lock(plock(p));
	}
	/* A discarded block keeps its address in the process it belongs
	 * to, and the copy may lie just there. The same file mapped twice
	 * needs two addresses, too, also when two threads did so at once. */
	nx2_mutex_lock(&ro_lock);
	int usable = r->state > 0;
	for (struct vma *v = (struct vma *)p->vmas; v && usable; v = v->next)
		usable = v->start >= r->addr + len || v->end <= r->addr;
	if (!usable) {
		ro_drop(r);
		r = NULL;
	}
	nx2_mutex_unlock(&ro_lock);
	return r;
}

/* MAP_FIXED on one or several contiguous private VMAs. Split the ends and
 * reclaim every required block before touching any bytes: a discarded block
 * can now belong to another process, even in the middle of the range. */
static long replace_data(struct nx2_proc *p, struct vma *first, uint64_t a, uint64_t len,
			 int prot, int anon, int fd, uint64_t off)
{
	uint64_t end = a + len, covered = a;
	struct vma *last = NULL;
	for (struct vma *q = first; covered < end; q = q->next) {
		if (!q || q->start > covered || q->end <= covered ||
		    (q->kind != NX2_VMA_ANON && q->kind != NX2_VMA_FILE && q->kind != NX2_VMA_STACK)) {
			NX2_LOGW(MEM, 3024, "pid %d: fixed mapping %#llx+%#llx over %s (kind %d, %#llx-%#llx, jit %d)", p->pid,
				 (unsigned long long)a, (unsigned long long)len, q ? "a non-data area" : "a hole",
				 q ? q->kind : -1, q ? (unsigned long long)q->start : 0ULL,
				 q ? (unsigned long long)q->end : 0ULL, q ? q->jit_area : 0);
			return -NX2_ENOMEM;
		}
		if (ro_own(p, q->hb))
			return -NX2_ENOMEM;
		last = q;
		covered = q->end;
	}
	if (split_data(p, last, end) || split_data(p, first, a))
		return -NX2_ENOMEM;
	if (first->start < a)
		first = first->next;
	for (struct vma *q = first; q && q->start < end; q = q->next)
		if (views_keep(p, q))
			return -NX2_ENOMEM;

	int discard = anon && !prot;
	if (!discard) {
		for (struct vma *q = first; q && q->start < end; q = q->next)
			if (hb_reclaim(q->hb))
				return -NX2_ENOMEM;
		if (nx2h_data_protect(a, len, NX2H_PROT_R | NX2H_PROT_W))
			return -NX2_ENOMEM;
		memset((void *)a, 0, len);
		if (!anon)
			priv_read(fd, (char *)a, len, off);
		if (hprot(prot) != (NX2H_PROT_R | NX2H_PROT_W) && nx2h_data_protect(a, len, hprot(prot)))
			return -NX2_ENOMEM;
	}
	for (struct vma *q = first; q && q->start < end; q = q->next) {
		/* Avoid clearing and protecting a whole block just to give it
		 * back. Reclaim always supplies fresh zero pages. */
		if (discard && !p->borrowed_by && q->kind == NX2_VMA_ANON && q->hb &&
		    !q->hb->hold.len && q->hb->len >= (1ULL << 20) &&
		    a <= q->hb->addr && end >= q->hb->addr + q->hb->len)
			nx2h_data_discard(&q->hb->hold, q->hb->addr, q->hb->len, p->pid);
		if (discard && !(q->hb && q->hb->hold.len)) {
			/* A partial discard stays backed. Zero even if the previous
			 * mapping was mprotected NONE (which preserves contents). */
			uint64_t bytes = q->end - q->start;
			if (!q->discarded) {
				if (!(q->prot & L_PROT_WRITE) && nx2h_data_protect(q->start, bytes, NX2H_PROT_R | NX2H_PROT_W))
					return -NX2_ENOMEM;
				memset((void *)q->start, 0, bytes);
				if (nx2h_data_protect(q->start, bytes, 0))
					return -NX2_ENOMEM;
			}
		}
		q->prot = prot;
		q->discarded = discard;
		if (q->kind != NX2_VMA_STACK)
			q->kind = anon ? NX2_VMA_ANON : NX2_VMA_FILE;
	}
	for (struct vma *q = first; q && q->start < end; q = q->next) {
		while (q->next && q->next->start == q->end && q->next->start < end &&
		       q->kind == q->next->kind && q->hb == q->next->hb &&
		       q->born_seq == q->next->born_seq) {   /* parts of one area again */
			struct vma *n = q->next;
			q->end = n->end;
			q->va_hi = n->va_hi;
			q->next = n->next;
			if (q->hb)
				q->hb->refs--;
			vma_free(n);
		}
		if (discard)
			hb_discard(p, q->hb);
	}
	return (long)a;
}

/* MAP_FIXED over areas of images: the contents change in place, the rights
 * the console gave the pages stay. The caller has looked that they allow it. */
static long image_replace(struct nx2_proc *p, uint64_t a, uint64_t e, int prot, int anon, int fd, uint64_t off)
{
	for (uint64_t c = a; c < e;) {
		struct vma *q = find(p, c);
		if (split_data(p, q, c) || !(q = find(p, c)) || split_data(p, q, e))
			return -NX2_ENOMEM;
		const uint64_t n = q->end - c;
		const int foreign = p->borrowed_by && !q->born_borrowed;   /* the contents come back, but nothing else would */
		int rc = 0;
		if (prot && anon) {
			int zero = 0;   /* .bss, mapped for the first time */
			for (int i = 0; i < nx2_elf_image(q->img)->nseg && q->waits && !q->changed; i++)
				zero |= c >= nx2_elf_image(q->img)->seg[i].file_end && q->end <= nx2_elf_image(q->img)->seg[i].end;
			rc = zero ? 0 : nx2_image_fill(q->img, c, NULL, n);
		} else if (prot) {
			char *buf = malloc(65536);
			for (uint64_t at = 0; buf && at < n && !rc; at += 65536) {
				uint64_t k = n - at < 65536 ? n - at : 65536;
				memset(buf, 0, k);
				long got = priv_read(fd, buf, k, off + (c - a) + at);
				rc = got < 0 ? (int)got : nx2_image_fill(q->img, c + at, buf, k);
			}
			rc = buf ? rc : -NX2_ENOMEM;
			free(buf);
		}
		if (rc)
			return rc;
		if (!foreign) {
			q->waits = !prot;
			q->changed = 1;
			q->prot = prot;
		}
		c = q->end;
	}
	for (struct vma *v = (struct vma *)p->vmas; !prot && v;) {
		struct vma *n = v->next;
		if (v->kind == NX2_VMA_IMAGE && v->start < e && v->end > a) {
			struct nx2_image *img = v->img;
			while (n && n->kind == NX2_VMA_IMAGE && n->img == img)
				n = n->next;
			uint64_t next = n ? n->start : 0;
			image_release(p, img);
			n = next ? find(p, next) : NULL;
		}
		v = n;
	}
	return (long)a;
}

/* Address space of the image window that no area has: a reservation, so what
 * comes next finds one. 0, or -ENOMEM: it belongs to somebody else. */
static int claim_holes(struct nx2_proc *p, uint64_t a, uint64_t e)
{
	while (a < e) {
		struct vma *v = (struct vma *)p->vmas;
		while (v && v->end <= a)
			v = v->next;
		if (v && v->start <= a) {
			a = v->end;
			continue;
		}
		uint64_t to = v && v->start < e ? v->start : e;
		if (nx2_va_window_of(a) != NX2_VA_IMAGE || nx2_va_claim(NX2_VA_IMAGE, a, to - a))
			return -NX2_ENOMEM;
		if (!(v = new_vma(a, to, RESV, 0))) {
			nx2_va_free(NX2_VA_IMAGE, a, to - a);
			return -NX2_ENOMEM;
		}
		insert(p, v);
		a = to;
	}
	return 0;
}

static long refused(struct nx2_proc *p, const char *why, uint64_t addr, uint64_t len, int prot, int flags, long err)
{
	const struct vma *v = find(p, addr);
	NX2_LOGW(MEM, 3025, "pid %d: mmap fixed %#llx+%#llx prot %d flags %#x: %s (%s kind %d %#llx-%#llx jit %d)", p->pid,
		 (unsigned long long)addr, (unsigned long long)len, prot, flags, why, v ? "in" : "outside any area",
		 v ? v->kind : -1, v ? (unsigned long long)v->start : 0ULL, v ? (unsigned long long)v->end : 0ULL,
		 v ? v->jit_area : 0);
	return err;
}

/* MAP_FIXED PROT_READ|PROT_EXEC of a static read-only code slice from an
 * already-loaded ELF image into a WDATA_JIT slab (libffi static trampolines).
 * Every instruction word must be plain unprivileged code (no svc/mrs/trap),
 * keeping the slab strictly W^X (RX code beside RW parameter pages).
 * Returns 1 if this is not a static code slice. Lock held. */
static long map_static_code(struct nx2_proc *p, struct vma *v, uint64_t addr, uint64_t len, int prot, int fd, uint64_t off)
{
	if (!v || v->kind != WDATA_JIT || v->jit_area || p->borrowed_by ||
	    prot != (L_PROT_READ | L_PROT_EXEC) || !len || addr < v->start || len > v->end - addr || (off & (PAGE - 1)))
		return 1;
	struct origin o;
	origin_of(fd, &o);
	if (!o.ino)
		return 1;
	const struct nx2_seg *match = NULL;
	for (struct nx2_image *img = p->images; img && !match; img = img->next) {
		if (img->file_dev != o.dev || img->file_ino != o.ino)
			continue;
		const struct nx2_elf_image *x = nx2_elf_image(img);
		for (int i = 0; i < x->nseg; i++) {
			const struct nx2_seg *s = &x->seg[i];
			const uint64_t flen = s->file_end - s->start;
			if ((s->prot & L_PROT_EXEC) && !(s->prot & L_PROT_WRITE) &&
			    off >= s->off && len <= flen && off - s->off <= flen - len) {
				match = s;
				break;
			}
		}
	}
	if (!match)
		return 1;
	uint8_t *buf = malloc(len);
	if (!buf)
		return -NX2_ENOMEM;
	long got = priv_read(fd, (char *)buf, len, off);
	if (got != (long)len) {
		free(buf);
		return got < 0 ? got : -NX2_EACCES;
	}
	const uint32_t *w = (const uint32_t *)(const void *)buf;
	for (size_t i = 0; i < len / 4; i++) {
		struct nx2_site site;
		uint32_t insn = w[i];
		int kind = nx2_classify(&insn, &site);
		if (kind) {
			NX2_LOGW(MEM, 3102, "pid %d: static code slice %s+%#llx has site %08x (kind %d), refused",
				 p->pid, o.path, (unsigned long long)(off + i * 4), insn, kind);
			free(buf);
			return -NX2_EACCES;
		}
	}
	const uint64_t slen = v->end - v->start;
	const size_t npages = (size_t)(slen / PAGE);
	const size_t p0 = (size_t)((addr - v->start) / PAGE);
	const size_t p1 = (size_t)((addr + len - v->start) / PAGE);
	uint8_t next_pp[NX2_JIT_MAX_ALLOC / PAGE];
	struct nx2h_range rr[NX2_JIT_MAX_ALLOC / PAGE];
	if (!v->jit_prot || npages > sizeof(next_pp) || p1 > npages) {
		free(buf);
		return -NX2_EINVAL;
	}
	memcpy(next_pp, v->jit_prot, npages);
	for (size_t i = p0; i < p1; i++)
		next_pp[i] = (uint8_t)prot;
	int nr = jit_build_ranges(next_pp, npages, rr, npages);
	if (nr <= 0 || nr > 32 || nx2h_image_unmap(v->start, v->stage, slen)) {
		free(buf);
		return -NX2_ENOMEM;
	}
	memcpy((uint8_t *)v->stage + (addr - v->start), buf, len);
	free(buf);
	if (nx2h_image_map(v->start, v->stage, slen, rr, nr)) {
		int old_nr = jit_build_ranges(v->jit_prot, npages, rr, npages);
		if (old_nr > 0)
			nx2h_image_map(v->start, v->stage, slen, rr, old_nr);
		return -NX2_ENOMEM;
	}
	memcpy(v->jit_prot, next_pp, npages);
	for (size_t i = p0; i < p1 && i < 64; i++)
		v->jit_gone &= ~(1ULL << i);
	if (p0 == 0 && p1 == npages)
		v->prot = prot;
	NX2_LOGI(MEM, 3103, "pid %d: static code slice %s+%#llx (%llu KiB) mapped RX at %#llx",
		 p->pid, o.path, (unsigned long long)off, (unsigned long long)(len >> 10), (unsigned long long)addr);
	return (long)addr;
}

/* mmap() at an address the program has chosen, privately: over areas of its
 * own. Every page keeps the memory that is there already; which one that is
 * depends on what the area was made for. */
static long map_fixed(struct nx2_proc *p, uint64_t addr, uint64_t raw, int prot, int flags, int fd, uint64_t off)
{
	const uint64_t len = UP(raw, PAGE), end = addr + len;
	const int anon = flags & L_MAP_ANONYMOUS;
	long r;
	if (flags & L_MAP_FIXED_NOREPLACE)
		for (const struct vma *v = (struct vma *)p->vmas; v && v->start < end; v = v->next)
			if (v->end > addr)
				return -NX2_EEXIST;
	if (anon && p->jit_area && (r = jit_area_mmap(p, addr, len, prot)) != 1)
		return r;
	if (claim_holes(p, addr, end)) {
		/* What lies there is not the program's; elsewhere on Linux it would be free. */
		if (flags & L_MAP_FIXED_NOREPLACE)
			return -NX2_EEXIST;
		return refused(p, "not in memory of the program", addr, len, prot, flags, -NX2_ENOMEM);
	}
	struct vma *v = find(p, addr);
	if (!anon) {
		r = v->kind == NX2_VMA_IMAGE ? image_segment(p, v, addr, len, prot, fd, off) : 1;
		if (r == 1 && v->kind == WDATA_JIT)
			r = map_static_code(p, v, addr, len, prot, fd, off);
		if (r == 1 && v->kind != NX2_VMA_IMAGE)
			r = map_elf(p, fd, addr, raw, prot, off, v);
		if (r != 1)
			return r;
	}
	if (prot & L_PROT_EXEC) {
		NX2_LOGW(MEM, 3021, "executable %s refused (JIT): %llu KiB", anon ? "anonymous memory" : "mapping of a part of a file",
			 (unsigned long long)(len >> 10));
		return -NX2_EACCES;
	}

	/* look first, change then */
	for (const struct vma *q = v; q && q->start < end; q = q->next) {
		uint64_t c = q->start > addr ? q->start : addr;
		switch (q->kind) {
		case RESV:
			if (q->jit_area)
				return refused(p, "a code range", addr, len, prot, flags, -NX2_ENOMEM);
			break;
		case WDATA:
			break;
		case NX2_VMA_IMAGE:
			if (q->img->shared || q->se)
				return -NX2_EACCES;
			if ((prot & L_PROT_WRITE) && !(nx2_image_rights(q->img, c) & NX2H_PROT_W))
				return refused(p, "code and constants of a library cannot be made writable", addr, len, prot, flags,
					       -NX2_EACCES);
			break;
		case NX2_VMA_ANON: case NX2_VMA_FILE: case NX2_VMA_STACK:
			break;
		default:
			return refused(p, "over memory it shares", addr, len, prot, flags, -NX2_ENOMEM);
		}
	}
	for (uint64_t c = addr, e; c < end; c = e) {
		v = find(p, c);
		const int data = v->kind == NX2_VMA_ANON || v->kind == NX2_VMA_FILE || v->kind == NX2_VMA_STACK;
		const uint64_t at = off + (c - addr);
		e = v->end;
		for (const struct vma *n = v->next; n && n->start == e && e < end; n = n->next) {
			if (data ? n->kind != NX2_VMA_ANON && n->kind != NX2_VMA_FILE && n->kind != NX2_VMA_STACK :
			    (v->kind == NX2_VMA_IMAGE) != (n->kind == NX2_VMA_IMAGE) || (n->kind != NX2_VMA_IMAGE && n->kind != RESV && n->kind != WDATA))
				break;
			e = n->end;
		}
		if (e > end)
			e = end;
		if (data) {
			r = replace_data(p, v, c, e - c, prot, anon, fd, at);
		} else if (v->kind == NX2_VMA_IMAGE) {
			r = image_replace(p, c, e, prot, anon, fd, at);
		} else {
			/* Reserved parts are committed; committed parts get fresh zero
			 * pages in place, or are given back (wdata_unuse). mozjemalloc
			 * (Firefox 162, LibreWolf) crosses several pieces at once. */
			r = 0;
			for (uint64_t d = c, pe; d < e && !r; d = pe) {
				struct vma *q = find(p, d);
				pe = q->end < e ? q->end : e;
				if (q->kind == RESV) {
					if (prot)
						r = resv_commit(p, q, d, pe - d);
				} else if (prot) {
					wdata_use(q, d, pe, 1);
				} else {
					wdata_unuse(p, q, d, pe, 0);
				}
			}
			if (!r && !anon && prot)
				r = priv_read(fd, (char *)c, e - c, at);
		}
		if (r < 0)
			return refused(p, "no memory", addr, len, prot, flags, r);
	}
	if (!prot)
		wdata_sweep(p);
	return (long)addr;
}

/* A device whose memory programs use directly: the kernel's own (KMS buffers,
 * which the display scans out; binder's receive buffers). Its address is the
 * same for everybody. 1: this is no device. */
#define SYS_NX2_DEV_MAP 251
#define SYS_NX2_DEV_UNMAP 254
static long map_device(struct nx2_proc *p, uint64_t len, int prot, int flags, int fd, uint64_t off)
{
	struct lkl_stat st;
	struct lkl_statfs fs;
	if (lkl_sys_fstat(fd, &st))
		return -9 /* EBADF */;
	const int type = st.st_mode & 0170000;
	if (type == 0040000)
		return -NX2_ENODEV;
	/* Refuse to copy a DMA-BUF of the kernel: it has no get_unmapped_area,
	 * and Mesa's llvmpipe then falls back cleanly to kms_swrast
	 * (PRIME -> MAP_DUMB on /dev/dri/card0). LKL exports /dmabuf:<name>, not
	 * just anonymous inodes. Identify the filesystem, independent of /proc and
	 * of names such as KWin's memfd:kwin-dmabuf-feedback-table. */
	if ((flags & L_MAP_SHARED) && !lkl_sys_fstatfs(fd, &fs) && fs.f_type == 0x444d4142 /* DMA_BUF_MAGIC */)
		return -NX2_EINVAL;
	/* eventfd, timerfd, BPF maps ...: no file, but memory of the kernel if
	 * anything. All of them share one inode number, too. The kernel knows
	 * which of them can be mapped and answers ENODEV for the others. */
	if (type != 0020000 && type)
		return 1;
	if (!type && !(flags & L_MAP_SHARED))
		return -NX2_ENODEV;
	long a[6] = { fd, (long)len, (long)(off >> 12), prot, flags & ~(L_MAP_FIXED | L_MAP_FIXED_NOREPLACE), 0 };
	long k = lkl_syscall(SYS_NX2_DEV_MAP, a);
	if (!type && k == -NX2_ENODEV)
		return k;       /* asked for on trial by many programs, nothing to report */
	if (k < 0 && k > -4096) {
		NX2_LOGW(MEM, 3042, "device mapping of %llu KiB at offset %#llx: %ld (device %llu:%llu)", (unsigned long long)(len >> 10),
			 (unsigned long long)off, k, (unsigned long long)(st.st_rdev >> 8 & 0xfff), (unsigned long long)(st.st_rdev & 0xff));
		return k;
	}
	struct vma *v = new_vma((uint64_t)k, (uint64_t)k + len, NX2_VMA_SHARED, prot);
	if (!v)
		return -NX2_ENOMEM;
	v->sh = NULL;   /* kernel memory: nothing to release */
	insert(p, v);
	return k;
}

/* /dev/zero is anonymous memory with a descriptor */
static int is_dev_zero(int fd)
{
	struct lkl_stat st;
	return !lkl_sys_fstat(fd, &st) && (st.st_mode & 0170000) == 0020000 && st.st_rdev == (1 << 8 | 5);
}

/* What a descriptor has to allow for a mapping. 0 or a negative errno. */
static int map_allowed(int fd, int prot, int shared)
{
	long fl = lkl_sys_fcntl(fd, LKL_F_GETFL, 0);
	if (fl < 0)
		return (int)fl;
	if (fl & LKL_O_PATH)
		return -9 /* EBADF */;
	if ((fl & 3) == LKL_O_WRONLY || (shared && (prot & L_PROT_WRITE) && (fl & 3) == LKL_O_RDONLY))
		return -NX2_EACCES;
	if (shared && (prot & L_PROT_WRITE)) {
		long seals = lkl_sys_fcntl(fd, LKL_F_GET_SEALS, 0);
		if (seals > 0 && (seals & (LKL_F_SEAL_WRITE | LKL_F_SEAL_FUTURE_WRITE)))
			return -NX2_EPERM;
	}
	return 0;
}

static long map_shared(struct nx2_proc *p, uint64_t len, int prot, int fd, uint64_t off)
{
	nx2_mutex_unlock(plock(p));   /* nothing is changed yet (read_aside) */
	struct shobj *o = sh_get(fd, fd < 0 ? 0 : off, len);
	nx2_mutex_lock(plock(p));
	if (!o)
		return -NX2_ENOMEM;
	uint64_t a = o->addr + (fd < 0 ? 0 : off - o->base);
	struct vma *v = new_vma(a, a + len, NX2_VMA_SHARED, prot);
	if (!v) {
		sh_put(o);
		return -NX2_ENOMEM;
	}
	v->sh = o;
	v->sh_fd = fd;
	if (prot & L_PROT_WRITE) {
		v->sh_rw = 1;
		nx2_mutex_lock(&sh_lock);
		o->rw_refs++;
		o->unsaved = 1;
		nx2_mutex_unlock(&sh_lock);
	}
	insert(p, v);
	return (long)a;
}

/* Addresses of p that lie there reserved, in large pieces. 0 also when somebody is changing them right now. */
uint64_t nx2_mm_huge(struct nx2_proc *p)
{
	uint64_t n = 0;
	if (!nx2_mutex_trylock(plock(p)))
		return 0;
	for (const struct vma *v = (const struct vma *)p->vmas; v; v = v->next)
		if (v->kind == RESV && v->end - v->start >= NX2_VA_HUGE / 4)
			n += v->end - v->start;
	nx2_mutex_unlock(plock(p));
	return n;
}

/* a new reservation (anonymous PROT_NONE) */
static long reserve(struct nx2_proc *p, uint64_t len, int flags)
{
	/* AArch64 ld.so over-reserves to meet ELF p_align. Small images only use
	 * a post-island (branch reach > 8 MiB). Keep the original alignment for
	 * large arenas. bionic puts a library anywhere into its reservation and
	 * may leave no room behind it. From a multiple of 2 MiB on, it does not
	 * add a gap of up to 64 MiB to small ones (linker_phdr.cpp,
	 * ReserveWithAlignmentPadding). */
	const int bionic = is_bionic(p);
	struct vma *kept = bionic && !(flags & L_MAP_NORESERVE) ? prep_next(p, len) : NULL;   /* the linker asks without */
	if (kept) {
		insert(p, kept);
		return (long)kept->start;
	}
	int small = len <= (8ULL << 20) && !bionic, huge = len >= NX2_VA_HUGE;   /* no library lies there: no slack */
	/* Room for the veneers (elf/image.c), nearly all of them behind it. Every
	 * other function of Chromium asks for the thread pointer: 329000 places,
	 * 10 MiB. Only for a library, which bionic's linker keeps like this. */
	const uint64_t behind = bionic && !(flags & L_MAP_NORESERVE) && len >= 64 * SLACK ? UP(len / 8, TWO_MB) : SLACK;
	uint64_t before = small || huge ? 0 : behind > 4 * SLACK ? behind / 4 : SLACK;
	uint64_t total = before + len + (huge ? 0 : behind);
	if (total < len)
		return -NX2_ENOMEM;
	/* 512 GiB is all there is, 300 to 400 of them are ours, and a web page inside an app keeps
	 * about 56 of them (Chromium: 16 and 8 for its allocator, 16 for the page,
	 * 16 for JavaScript). What it wants in the size of a power of two it wants
	 * at a multiple of that. Told another address, it asks for twice as much to
	 * cut out what fits. And V8 takes half as soon as it does not get 32. */
	if (bionic && len > NX2_VA_MOST_AT_ONCE)
		return -NX2_ENOMEM;
	const uint64_t whole = bionic && huge && !(len & (len - 1)) ? len < NX2_VA_MOST_ALIGNED ? len : NX2_VA_MOST_ALIGNED : TWO_MB;
	uint64_t a = nx2_va_alloc(NX2_VA_IMAGE, total, small ? 65536 : whole, before);
	if (!a && whole > TWO_MB)
		a = nx2_va_alloc(NX2_VA_IMAGE, total, TWO_MB, before);
	if (!a)
		return -NX2_ENOMEM;
	struct vma *v = new_vma(a + before, a + before + len, RESV, 0);
	if (!v) {
		nx2_va_free(NX2_VA_IMAGE, a, total);
		return -NX2_ENOMEM;
	}
	v->va_lo = a;
	v->va_hi = a + total;
	insert(p, v);
	return (long)(a + before);
}

/* ---- data window ---- */
/* The host chooses the place: one block of its own. */
static long map_block(struct nx2_proc *p, uint64_t len, int prot, int anon, int fd, uint64_t off)
{
	struct hblock *hb = calloc(1, sizeof(*hb));
	uint64_t at = 0;
	if (hb && !anon && prot == L_PROT_READ && len >= ROFILE_MIN)
		hb->ro = ro_get(p, fd, off, len);
	if (hb && hb->ro) {
		at = hb->ro->addr;
	} else if (!hb || nx2h_data_map_private(&at, len, p->pid)) {
		free(hb);
		return -NX2_ENOMEM;
	}
	hb->addr = at;
	hb->len = len;
	hb->refs = 1;
	long r = !anon && !hb->ro ? read_aside(p, fd, (char *)at, len, off) : 0;
	if (r < 0) {
		hb_put(hb);
		return r;
	}
	struct vma *v = new_vma(at, at + len, anon ? NX2_VMA_ANON : NX2_VMA_FILE, prot);
	if (!v || (!hb->ro && hprot(prot) != (NX2H_PROT_R | NX2H_PROT_W) && nx2h_data_protect(at, len, hprot(prot)))) {
		vma_free(v);
		hb_put(hb);
		return -NX2_ENOMEM;
	}
	v->hb = hb;
	insert(p, v);
	return (long)at;
}

/* At a, or where there is room (0): simulator without data_anywhere. */
static long map_pages(struct nx2_proc *p, uint64_t a, uint64_t len, int prot, int anon, int fd, uint64_t off)
{
	if (a && nx2_va_claim(NX2_VA_DATA, a, len)) {
		NX2_LOGW(MEM, 3023, "fixed mapping over foreign pages at %#llx", (unsigned long long)a);
		return -NX2_ENOMEM;
	}
	if (!a && !(a = nx2_va_alloc(NX2_VA_DATA, len, len >= TWO_MB ? TWO_MB : PAGE, 0)))
		return -NX2_ENOMEM;
	long r = commit_data(a, len, L_PROT_READ | L_PROT_WRITE);
	if (r) {
		nx2_va_free(NX2_VA_DATA, a, len);
		return r;
	}
	r = anon ? 0 : priv_read(fd, (char *)a, len, off);
	struct vma *v = r < 0 ? NULL : new_vma(a, a + len, anon ? NX2_VMA_ANON : NX2_VMA_FILE, prot);
	if (!v || (hprot(prot) != (NX2H_PROT_R | NX2H_PROT_W) && nx2h_data_protect(a, len, hprot(prot)))) {
		vma_free(v);
		nx2h_data_unmap(a, len);
		nx2_va_free(NX2_VA_DATA, a, len);
		return r < 0 ? r : -NX2_ENOMEM;
	}
	insert(p, v);
	return (long)a;
}

/* ---- low-4GiB window mappings (WP23 / low.h) ---- */
static void low_coalesce(struct nx2_proc *p, uint64_t lo, uint64_t hi)
{
	for (struct vma *v = (struct vma *)p->vmas; v && v->start < hi; v = v->next) {
		if (v->end <= lo || v->kind != LOW)
			continue;
		while (v->next && v->next->kind == LOW && v->next->start == v->end &&
		       v->next->start < hi && v->prot == v->next->prot &&
		       v->born_seq == v->next->born_seq && v->born_borrowed == v->next->born_borrowed) {
			struct vma *n = v->next;
			v->end = n->end;
			v->va_hi = n->va_hi;
			v->next = n->next;
			vma_free(n);
		}
	}
}

static long map_low(struct nx2_proc *p, uint64_t hint, uint64_t len, int prot, int anon, int fd, uint64_t off)
{
	if (prot & L_PROT_EXEC) {
		NX2_LOGW(MEM, 3021, "pid %d: executable low-4GiB %s refused: %llu KiB", p->pid,
			 anon ? "anonymous memory" : "file mapping", (unsigned long long)(len >> 10));
		return -NX2_EACCES;
	}
	if (len >= NX2P_LOW_END) {
		NX2_LOGW(MEM, 3084, "pid %d: low-4GiB mmap hint=%#llx len=%#llx exceeds 4 GiB", p->pid,
			 (unsigned long long)hint, (unsigned long long)len);
		return -NX2_ENOMEM;
	}
	uint64_t align = !(hint & 0x3fffULL) && len >= 0x4000ULL ? 0x4000ULL : PAGE;
	uint64_t a = nx2p_low_reserve(hint, len, align, p->pid);
	if (!a)
		return -NX2_ENOMEM;
	if (prot) {
		int rc = nx2p_low_commit(a, len);
		if (rc) {
			nx2p_low_release(a, len, p->pid);
			NX2_LOGW(MEM, 3084, "pid %d: low-4GiB commit %#llx+%#llx failed: %s", p->pid,
				 (unsigned long long)a, (unsigned long long)len, nx2h_strerror(rc));
			return -NX2_ENOMEM;
		}
		if (!anon) {
			long r = read_aside(p, fd, (char *)(uintptr_t)a, len, off);
			if (r < 0) {
				nx2p_low_release(a, len, p->pid);
				return r;
			}
		}
	}
	struct vma *v = new_vma(a, a + len, LOW, prot);
	if (!v) {
		nx2p_low_release(a, len, p->pid);
		return -NX2_ENOMEM;
	}
	insert(p, v);
	return (long)a;
}

static long map_fixed_low(struct nx2_proc *p, uint64_t addr, uint64_t len, int prot, int flags, int fd, uint64_t off)
{
	const int anon = flags & L_MAP_ANONYMOUS;
	const int noreplace = flags & L_MAP_FIXED_NOREPLACE;
	if (addr >= NX2P_LOW_END || len > NX2P_LOW_END - addr) {
		if (noreplace)
			return -NX2_EEXIST;
		NX2_LOGW(MEM, 3084, "pid %d: low-4GiB fixed mmap %#llx+%#llx crosses 4 GiB", p->pid,
			 (unsigned long long)addr, (unsigned long long)len);
		return -NX2_ENOMEM;
	}
	if (prot & L_PROT_EXEC) {
		NX2_LOGW(MEM, 3021, "pid %d: executable fixed low-4GiB %s refused: %llu KiB", p->pid,
			 anon ? "anonymous memory" : "file mapping", (unsigned long long)(len >> 10));
		return -NX2_EACCES;
	}
	const uint64_t end = addr + len;
	if (noreplace) {
		for (const struct vma *v = (struct vma *)p->vmas; v && v->start < end; v = v->next)
			if (v->end > addr)
				return -NX2_EEXIST;
		if (nx2p_low_claim(addr, len, p->pid))
			return -NX2_EEXIST;
		if (prot) {
			int rc = nx2p_low_commit(addr, len);
			if (rc) {
				nx2p_low_release(addr, len, p->pid);
				NX2_LOGW(MEM, 3084, "pid %d: low-4GiB fixed commit %#llx+%#llx failed: %s", p->pid,
					 (unsigned long long)addr, (unsigned long long)len, nx2h_strerror(rc));
				return -NX2_ENOMEM;
			}
			if (!anon) {
				long r = priv_read(fd, (char *)(uintptr_t)addr, len, off);
				if (r < 0) {
					nx2p_low_release(addr, len, p->pid);
					return r;
				}
			}
		}
		struct vma *v = new_vma(addr, end, LOW, prot);
		if (!v) {
			nx2p_low_release(addr, len, p->pid);
			return -NX2_ENOMEM;
		}
		insert(p, v);
		return (long)addr;
	}
	/* MAP_FIXED below 4 GiB: verify all existing overlapping VMAs are LOW. */
	for (const struct vma *q = (struct vma *)p->vmas; q && q->start < end; q = q->next)
		if (q->end > addr && q->kind != LOW)
			return refused(p, "low-4GiB fixed over non-low area", addr, len, prot, flags, -NX2_ENOMEM);
	/* Claim any unmapped holes in [addr, end) from the global low window. */
	struct { uint64_t lo, hi; struct vma *v; } holes[32];
	int nholes = 0;
	for (uint64_t at = addr; at < end;) {
		struct vma *q = (struct vma *)p->vmas;
		while (q && q->end <= at)
			q = q->next;
		if (q && q->start <= at) {
			at = q->end;
			continue;
		}
		uint64_t to = q && q->start < end ? q->start : end;
		if (nholes >= 32 || nx2p_low_claim(at, to - at, p->pid)) {
			while (nholes--) {
				unlink_vma(p, holes[nholes].v);
				vma_free(holes[nholes].v);
				nx2p_low_release(holes[nholes].lo, holes[nholes].hi - holes[nholes].lo, p->pid);
			}
			NX2_LOGW(MEM, 3084, "pid %d: low-4GiB fixed mmap %#llx+%#llx unavailable", p->pid,
				 (unsigned long long)addr, (unsigned long long)len);
			return -NX2_ENOMEM;
		}
		struct vma *hv = new_vma(at, to, LOW, 0);
		if (!hv) {
			nx2p_low_release(at, to - at, p->pid);
			while (nholes--) {
				unlink_vma(p, holes[nholes].v);
				vma_free(holes[nholes].v);
				nx2p_low_release(holes[nholes].lo, holes[nholes].hi - holes[nholes].lo, p->pid);
			}
			return -NX2_ENOMEM;
		}
		insert(p, hv);
		holes[nholes++] = (typeof(holes[0])){ at, to, hv };
		at = to;
	}
	struct vma *first = find(p, addr), *last = find(p, end - 1);
	if (!first || !last || split_data(p, last, end) || split_data(p, first, addr)) {
		while (nholes--) {
			unlink_vma(p, holes[nholes].v);
			vma_free(holes[nholes].v);
			nx2p_low_release(holes[nholes].lo, holes[nholes].hi - holes[nholes].lo, p->pid);
		}
		return -NX2_ENOMEM;
	}
	first = find(p, addr);
	for (struct vma *q = first; q && q->start < end; q = q->next)
		if (views_keep(p, q)) {
			while (nholes--) {
				unlink_vma(p, holes[nholes].v);
				vma_free(holes[nholes].v);
				nx2p_low_release(holes[nholes].lo, holes[nholes].hi - holes[nholes].lo, p->pid);
			}
			return -NX2_ENOMEM;
		}
	if (!prot) {
		nx2p_low_decommit(addr, len);
	} else {
		int rc = nx2p_low_commit(addr, len);
		if (rc) {
			while (nholes--) {
				unlink_vma(p, holes[nholes].v);
				vma_free(holes[nholes].v);
				nx2p_low_release(holes[nholes].lo, holes[nholes].hi - holes[nholes].lo, p->pid);
			}
			NX2_LOGW(MEM, 3084, "pid %d: low-4GiB fixed commit %#llx+%#llx failed: %s", p->pid,
				 (unsigned long long)addr, (unsigned long long)len, nx2h_strerror(rc));
			return -NX2_ENOMEM;
		}
		memset((void *)(uintptr_t)addr, 0, len);
		if (!anon) {
			long r = priv_read(fd, (char *)(uintptr_t)addr, len, off);
			if (r < 0) {
				while (nholes--) {
					unlink_vma(p, holes[nholes].v);
					vma_free(holes[nholes].v);
					nx2p_low_release(holes[nholes].lo, holes[nholes].hi - holes[nholes].lo, p->pid);
				}
				return r;
			}
		}
	}
	for (struct vma *q = first; q && q->start < end; q = q->next)
		q->prot = prot;
	low_coalesce(p, addr, end);
	return (long)addr;
}

/* A window into a file, only to read. The one object that everybody shares (map_shared) holds the whole file, in
 * one piece: whoever checks the signature of a large app goes through it a megabyte at a time, and whoever opens
 * one wants twelve kilobytes. An app of 200 MB took the phone 700 that way, and on the console, where the memory
 * that is left lies in pieces of 50, it could not be installed at all (run 0029). A copy of the window is as good
 * when nobody can change the file, or when it is a large one on a disk that was opened only to read. */
static int only_a_window(int fd, uint64_t len)
{
	struct lkl_stat st;
	struct lkl_statfs fs;
	if (lkl_sys_fstatfs(fd, &fs) || fs.f_type != 0xEF53 /* ext4 */ || lkl_sys_fstat(fd, &st) ||
	    (st.st_mode & 0170000) != 0100000 || len > (uint64_t)st.st_size / 2)
		return 0;
	if (fs.f_flags & 1 /* ST_RDONLY */)
		return 1;
	const long how = lkl_sys_fcntl((unsigned)fd, LKL_F_GETFL, 0);
	return how >= 0 && !(how & LKL_O_ACCMODE) && st.st_size >= 16 << 20;
}

/* A mapping that takes this long is felt, so the log says which file it was. */
static void say_slow(const struct nx2_proc *p, uint64_t began, uint64_t had_lock, uint64_t len, const struct origin *o)
{
	const uint64_t now = nx2h_monotonic_ns(), SLOW_NS = 250000000;
	if (now - began >= SLOW_NS)
		NX2_LOGI(MEM, 3113, "pid %d (%s): %llu KiB of %s took %llu ms, %llu of them waiting for the program's lock", p->pid,
			 p->exe, (unsigned long long)(len >> 10), o ? o->path : "memory", (unsigned long long)((now - began) / 1000000),
			 (unsigned long long)((had_lock - began) / 1000000));
}

long nx2_mm_mmap(struct nx2_proc *p, uint64_t addr, uint64_t len, int prot, int flags, int fd, uint64_t off)
{
	return nx2_mm_mmap_from(p, addr, len, prot, flags, fd, off, 0);
}

long nx2_mm_mmap_from(struct nx2_proc *p, uint64_t addr, uint64_t len, int prot, int flags, int fd, uint64_t off,
		      uint64_t caller)
{
	const uint64_t raw = len;
	const int fixed = flags & (L_MAP_FIXED | L_MAP_FIXED_NOREPLACE);
	if (!len || len > UINT64_MAX - (PAGE - 1) || (off & (PAGE - 1)) || (fixed && (addr & (PAGE - 1))) ||
	    !(flags & (L_MAP_SHARED | L_MAP_PRIVATE)))
		return -NX2_EINVAL;
	len = UP(len, PAGE);
	addr = DOWN(addr, PAGE);
	prot &= L_PROT_READ | L_PROT_WRITE | L_PROT_EXEC;   /* BTI and MTE: not announced, and Linux ignores them then */
	if (fixed && addr > UINT64_MAX - len)
		return -NX2_ENOMEM;
	int shared = flags & L_MAP_SHARED;
	int anon = flags & L_MAP_ANONYMOUS;
	struct origin o;
	long ret;
	if (!anon) {
		if ((ret = map_allowed(fd, prot, shared)))
			return ret;
		if (off > INT64_MAX - len)
			return -75 /* EOVERFLOW */;
		if (is_dev_zero(fd)) {
			anon = L_MAP_ANONYMOUS;
			flags |= anon;
		} else {
			origin_of(fd, &o);
			if (shared && !fixed && prot == L_PROT_READ && only_a_window(fd, len)) {
				shared = 0;
				flags = (flags & ~L_MAP_SHARED) | L_MAP_PRIVATE;
			}
		}
	}
	const uint64_t began = nx2h_monotonic_ns();
	nx2_mutex_lock(plock(p));
	const uint64_t had_lock = nx2h_monotonic_ns();

	/* ---- a file as code that others can write to ----
	 * Programs that make code at run time and may not have memory for both
	 * try this next: one mapping to write to, one to run (libffi, orc). The
	 * second would hold the bytes and could not run. Told so, they go on
	 * without; told that it worked, they end with the first call. */
	if (shared && (prot & L_PROT_EXEC)) {
		NX2_LOGW(MEM, 3021, "executable shared file memory refused (JIT): %llu KiB", (unsigned long long)(len >> 10));
		ret = -NX2_EACCES;
		goto out;
	}
	if (!anon && (ret = map_device(p, len, prot, flags, fd, off)) != 1) {
		if (ret > 0)
			name_file(p, (uint64_t)ret, (uint64_t)ret + len, off, &o);
		goto out;
	}
	if (shared && fixed) {
		/* The one object for everybody has its place already. A copy is as
		 * good as long as nobody can change the file. */
		struct lkl_statfs fs;
		if (anon || (prot & L_PROT_WRITE) || lkl_sys_fstatfs(fd, &fs) || !(fs.f_flags & 1 /* ST_RDONLY */)) {
			ret = refused(p, "shared memory has an address already", addr, len, prot, flags, -NX2_EINVAL);
			goto out;
		}
	}
	if (fixed && addr < NX2P_LOW_END) {
		ret = map_fixed_low(p, addr, len, prot, flags, fd, off);
	} else if (!fixed && !shared && addr > 0 && addr < NX2P_LOW_END && len < NX2P_LOW_END) {
		/* a hint, and the Java runtime means it. Chromium asks for 32 GiB this way, wherever they may be */
		ret = map_low(p, addr, len, prot, anon, fd, off);
	} else if (fixed && !(nx2_va_window_of(addr) == NX2_VA_DATA && !anywhere() && !find(p, addr))) {
		ret = map_fixed(p, addr, raw, prot, flags, fd, off);
	} else if (fixed) {
		ret = map_pages(p, addr, len, prot, anon, fd, off);
	} else if (shared) {
		ret = map_shared(p, len, prot, anon ? -1 : fd, off);
	} else if (!anon && (ret = map_elf(p, fd, 0, raw, prot, off, NULL)) != 1) {
		goto out;   /* named already */
	} else if (prot & L_PROT_EXEC) {
		NX2_LOGW(MEM, 3021, "executable %s refused (JIT): %llu KiB", anon ? "anonymous memory" : "mapping of a part of a file",
			 (unsigned long long)(len >> 10));
		ret = -NX2_EACCES;
	} else if (anon && !prot) {
		/* bionic: with MAP_NORESERVE it keeps room for its own memory, a
		 * thread's stack or a large block, and uses nearly all of it at once
		 * (pthread_create.cpp, scudo's secondary). That comes from the
		 * console's memory as it is. Only room for a library, which its
		 * linker keeps without the flag, has to lie where code can be; there
		 * each piece takes one of the loader's 4096 places. */
		const int own = (flags & L_MAP_NORESERVE) && len <= AT_ONCE && anywhere() && is_bionic(p);
		ret = own ? map_block(p, len, 0, 1, -1, 0) : reserve(p, len, flags);
	} else {
		/* ---- W^X JIT slab in IMAGE_WINDOW (LLVMpipe / opt-in JIT) ----
		 * and for whoever wants memory beside a library: that is LuaJIT (mpv,
		 * Luanti). Its code has to be within 62 MiB of the library's, and it is
		 * writable or executable, never both. */
		uint64_t beside = addr && nx2_va_window_of(addr) == NX2_VA_IMAGE ? addr : 0, ja = 0;
		int tramp = 0;
		if (!beside && !p->jit_ok && p->has_tramp && caller && anon &&
		    prot == (L_PROT_READ | L_PROT_WRITE) && len <= NX2_JIT_MAX_ALLOC) {
			const struct vma *cv = find(p, caller);
			tramp = cv && cv->kind == NX2_VMA_IMAGE && cv->img && cv->img->tramp;
		}
		if ((p->jit_ok || beside || tramp) && anon && prot == (L_PROT_READ | L_PROT_WRITE) &&
		    len <= NX2_JIT_MAX_ALLOC && p->jit_maps < NX2_JIT_MAX_MAPS)
			ja = jit_alloc_vma(p, len, beside);
		ret = ja ? (long)ja : anywhere() ? map_block(p, len, prot, anon, fd, off) : map_pages(p, 0, len, prot, anon, fd, off);
	}
	/* names: the segments of an ELF object have theirs already */
	if (ret > 0) {
		const struct vma *v = find(p, (uint64_t)ret);
		if (anon)
			unname(p, (uint64_t)ret, (uint64_t)ret + len);
		else if (v && (v->kind != NX2_VMA_IMAGE || v->changed))
			name_file(p, (uint64_t)ret, (uint64_t)ret + len, off, &o);
	}
out:
	if (ret > 0)
		publish(p, (uint64_t)ret, (uint64_t)ret + len);
	else if (fixed)
		publish(p, addr, addr + len);   /* a part may have changed before it failed */
	nx2_mutex_unlock(plock(p));
	say_slow(p, began, had_lock, len, anon ? NULL : &o);
	return ret;
}

static uint64_t sh_mem(uint64_t cap)
{
	uint64_t at = 0;
	if (anywhere())
		return nx2h_data_map(&at, cap) ? 0 : at;
	at = nx2_va_alloc(NX2_VA_DATA, cap, TWO_MB, 0);
	if (at && commit_data(at, cap, L_PROT_READ | L_PROT_WRITE)) {
		nx2_va_free(NX2_VA_DATA, at, cap);
		at = 0;
	}
	return at;
}

/* ---- contents that could not be written back ----
 * A program fills a memfd through a mapping, sends the descriptor to another
 * one, closes its own and unmaps last (glycin, which loads the pictures of
 * GTK programs). Then no descriptor is left to write through, and a memfd has
 * no name. On Linux the pages belong to the file anyway; here they were lost
 * until 0.5.5, and the picture was black unless the receiver was faster.
 * Such an object now stays without a mapping, a stray, until somebody comes
 * with a descriptor of that file (sh_get, nx2_mm_settle). If nobody does, the
 * file is gone as well: the oldest go when there are too many or after a while. */
#define STRAY_BYTES (64ULL << 20)
#define STRAY_NS 20000000000ULL
int nx2_mm_strays;                   /* how many (sh_lock; read without it to save a look) */

static void sh_unlink(struct shobj *o)   /* sh_lock held */
{
	for (struct shobj **q = &shobjs; *q; q = &(*q)->next)
		if (*q == o) {
			*q = o->next;
			break;
		}
	if (o->stray_since)
		__atomic_store_n(&nx2_mm_strays, nx2_mm_strays - 1, __ATOMIC_RELEASE);
	o->stray_since = 0;
}

static void sh_free(struct shobj *o)     /* unlinked; no lock */
{
	nx2h_data_unmap(o->addr, o->cap);
	if (!anywhere())
		nx2_va_free(NX2_VA_DATA, o->addr, o->cap);
	free(o->path);
	free(o);
}

/* takes the strays that have to go out of the list: a chain for sh_free. sh_lock held */
static struct shobj *sh_expired(uint64_t now)
{
	struct shobj *gone = NULL;
	for (;;) {
		struct shobj *old = NULL;
		uint64_t bytes = 0;
		for (struct shobj *o = shobjs; o; o = o->next)
			if (o->stray_since) {
				bytes += o->cap;
				if (!old || o->stray_since < old->stray_since)
					old = o;
			}
		if (!old || (bytes <= STRAY_BYTES && now - old->stray_since < STRAY_NS))
			return gone;
		sh_unlink(old);
		old->next = gone;
		gone = old;
	}
}

static void sh_free_all(struct shobj *gone)
{
	while (gone) {
		struct shobj *o = gone;
		gone = o->next;
		sh_free(o);
	}
}

/* no program is left that could come for one */
void nx2_mm_forget_strays(void)
{
	nx2_mutex_lock(&sh_lock);
	struct shobj *gone = sh_expired(UINT64_MAX);
	nx2_mutex_unlock(&sh_lock);
	sh_free_all(gone);
}

static void sh_put(struct shobj *o)
{
	struct shobj *gone = NULL;
	nx2_mutex_lock(&sh_lock);
	if (--o->refs > 0 || o->sysv == 1) {
		nx2_mutex_unlock(&sh_lock);
		return;
	}
	if (o->unsaved && (o->dev || o->ino) && !o->sysv) {
		o->stray_since = nx2h_monotonic_ns() | 1;
		__atomic_store_n(&nx2_mm_strays, nx2_mm_strays + 1, __ATOMIC_RELEASE);
		gone = sh_expired(o->stray_since);
	} else {
		sh_unlink(o);
		o->next = NULL;
		gone = o;
	}
	nx2_mutex_unlock(&sh_lock);
	sh_free_all(gone);
}

/* A mapping outlives its descriptor: most programs close that right after
 * mmap(). The file is then written back by its name. */
static char *sh_path(int fd)
{
	char link[32], name[1024];
	snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
	long n = lkl_sys_readlinkat(LKL_AT_FDCWD, link, name, sizeof(name) - 1);
	if (n <= 0 || n >= (long)sizeof(name) - 1 || name[0] != '/')
		return NULL;
	name[n] = 0;
	return strdup(name);
}

/* The kernel does not know about the mapping: once the file is deleted, its
 * inode number may belong to a new one, even at the same name. */
static uint64_t sh_born(int fd)
{
	struct lkl_statx sx;
	if (lkl_sys_statx(fd, "", LKL_AT_EMPTY_PATH, LKL_STATX_BTIME, &sx) || !(sx.stx_mask & LKL_STATX_BTIME))
		return 0;
	return (uint64_t)sx.stx_btime.tv_sec * 1000000000ULL + sx.stx_btime.tv_nsec;
}

/* the object for fd (in the calling task's table; fd < 0: anonymous) with
 * at least off+len bytes; a reference is taken */
static struct shobj *sh_get(int fd, uint64_t off, uint64_t len)
{
	if (!len || len > UINT64_MAX - (PAGE - 1) || off > UINT64_MAX - (PAGE - 1) - len)
		return NULL;
	uint64_t need = UP(off + len, PAGE), dev = 0, ino = 0, size = 0;
	int named = 0;               /* not a memfd or an unlinked file */
	if (fd >= 0) {
		struct lkl_stat st;
		if (lkl_sys_fstat(fd, &st))
			return NULL;
		dev = st.st_dev;
		ino = st.st_ino;
		size = (uint64_t)st.st_size;
		named = st.st_nlink > 0;
		if (size > UINT64_MAX - (PAGE - 1))
			return NULL;
	}
	struct shobj *gone = NULL;
again:
	nx2_mutex_lock(&sh_lock);
	struct shobj *o = NULL;
	uint64_t lo = off, hi = need, limit = UINT64_MAX, born = 0;
	int pieces = 0, asked = 0;
	for (struct shobj *x = fd >= 0 ? shobjs : NULL, *next; x; x = next) {
		next = x->next;
		if (x->dev != dev || x->ino != ino)
			continue;
		if (x->loading) {   /* another program is just reading this file */
			nx2_mutex_unlock(&sh_lock);
			nx2p_fiber_sleep(1000000);
			goto again;
		}
		if (x->stray_since && x->born) {   /* it found its file again, unless that number belongs to a new one */
			if (!asked++)
				born = sh_born(fd);
			if (born != x->born) {
				sh_unlink(x);
				x->next = gone;
				gone = x;
				continue;
			}
		}
		pieces++;
		const uint64_t end = x->base + x->cap;
		if (x->base <= off && need <= end) {
			o = x;
		} else if (x->base < need && off < end) {   /* a part of it: the new one takes its place */
			lo = x->base < lo ? x->base : lo;
			hi = end > hi ? end : hi;
		} else if (x->base >= need && x->base < limit) {
			limit = x->base;
		}
	}
	if (o) {
		if (o->stray_since) {
			sh_unlink(o);
			o->next = shobjs;
			shobjs = o;
		}
		o->refs++;
		nx2_mutex_unlock(&sh_lock);
		sh_free_all(gone);
		return o;
	}
	/* the first one is for all of the file, others go on from there */
	if (!pieces)
		lo = 0;
	if (hi < UP(size, PAGE))
		hi = UP(size, PAGE);
	if (hi > limit)
		hi = limit;
	const uint64_t want = hi - lo;
	uint64_t cap = nx2_sh_capacity(want, fd < 0);
	if (cap > limit - lo)
		cap = want;
	struct shobj *n = calloc(1, sizeof(*n));
	uint64_t a = n ? sh_mem(cap) : 0;
	if (!a && n && cap > want) {
		cap = want;
		a = sh_mem(cap);
		if (a)
			NX2_LOGI(MEM, 3046, "shared mapping without growth reserve: %llu KiB",
				 (unsigned long long)(cap >> 10));
	}
	if (!a) {
		free(n);
		nx2_mutex_unlock(&sh_lock);
		sh_free_all(gone);
		struct nx2h_stats st;
		nx2h_stats(&st);
		NX2_LOGW(MEM, 3040, "shared mapping of %llu KiB: no memory, need=%llu file=%llu free=%llu KiB maps=%llu",
			 (unsigned long long)(cap >> 10), (unsigned long long)(need >> 10),
			 (unsigned long long)(size >> 10), (unsigned long long)(st.mem_free >> 10),
			 (unsigned long long)st.data_maps);
		return NULL;
	}
	n->dev = dev;
	n->ino = ino;
	n->base = lo;
	n->addr = a;
	n->cap = cap;
	n->refs = 1;
	n->path = named ? sh_path(fd) : NULL;
	n->born = fd >= 0 ? sh_born(fd) : 0;
	const uint64_t there = fd >= 0 && size > lo ? (size - lo < cap ? size - lo : cap) : 0;
	if (there && !pieces) {
		/* A large file comes from the card for up to seconds, and everybody who maps one needs this list: the whole
		 * phone stood still meanwhile. So it is free; only who wants the same file waits for it, above. Nobody can
		 * have changed anything through a mapping yet, so the file itself is what counts (priv_read). */
		n->loading = 1;
		n->next = shobjs;
		shobjs = n;
		nx2_mutex_unlock(&sh_lock);
		sh_free_all(gone);
		memset((void *)a, 0, cap);
		const int broken = nx2_lkl_pread_chunked(fd, (char *)a, there, lo) == -LKL_EINTR;
		nx2_mutex_lock(&sh_lock);
		n->loading = 0;
		if (broken)   /* the program is being ended: nobody else may get half a file */
			sh_unlink(n);
		nx2_mutex_unlock(&sh_lock);
		if (broken) {
			sh_free(n);
			n = NULL;
		}
		return n;
	}
	memset((void *)a, 0, cap);
	if (there)
		nx2_lkl_pread_chunked(fd, (char *)a, there, lo);
	for (struct shobj *x = pieces ? shobjs : NULL, *next; x; x = next) {
		next = x->next;
		if (x->dev != dev || x->ino != ino || x->base >= lo + cap || lo >= x->base + x->cap)
			continue;
		/* The contents move; mappings made before keep the old copy (the
		 * compositor maps again when a pool is resized). */
		memcpy((char *)a + (x->base - lo), (void *)x->addr, x->cap);
		n->unsaved |= x->unsaved;
		NX2_LOGW(MEM, 3041, "shared object of inode %llu moved: %llu -> %llu KiB", (unsigned long long)ino,
			 (unsigned long long)(x->cap >> 10), (unsigned long long)(cap >> 10));
		if (x->stray_since) {
			sh_unlink(x);
			x->next = gone;
			gone = x;
		} else {
			x->dev = x->ino = 0;
		}
	}
	n->next = shobjs;
	shobjs = n;
	nx2_mutex_unlock(&sh_lock);
	sh_free_all(gone);
	return n;
}

void *nx2_shared_get(int lkl_fd, uint64_t len)
{
	struct shobj *o = sh_get(lkl_fd, 0, len);
	return o ? (void *)o->addr : NULL;
}

void nx2_shared_put(void *addr)
{
	nx2_mutex_lock(&sh_lock);
	struct shobj *o = shobjs;
	while (o && o->addr != (uint64_t)addr)
		o = o->next;
	nx2_mutex_unlock(&sh_lock);
	if (o)
		sh_put(o);
}

/* Writes all of the object through fd if fd is a writable descriptor of its
 * file. 1: written, 0: not this file or not writable, -1: write failed. */
static int sh_write_fd(struct shobj *o, int fd)
{
	struct lkl_stat st;
	if (fd < 0 || lkl_sys_fstat(fd, &st) || st.st_dev != o->dev || st.st_ino != o->ino ||
	    (o->born && sh_born(fd) != o->born))
		return 0;
	/* O_RDONLY descriptors of the same inode exist (Firefox reopens its
	 * memfd through /proc/self/fd read-only before sealing): skip them */
	long fl = lkl_sys_fcntl(fd, LKL_F_GETFL, 0);
	if (fl < 0 || (fl & 3) == 0 /* O_RDONLY */)
		return 0;
	const uint64_t left = (uint64_t)st.st_size > o->base ? (uint64_t)st.st_size - o->base : 0;
	uint64_t n = left < o->cap ? left : o->cap, done = 0;
	int interrupted = 0;
	while (done < n) {
		long w = lkl_sys_pwrite64(fd, (const char *)o->addr + done, n - done, (long)(o->base + done));
		/* No return to guest signal delivery during exit. A pending
		 * SIGKILL can interrupt every retry while we own the mm lock. */
		if (w == -LKL_EINTR && ++interrupted < 4)
			continue;
		if (w == -LKL_EINTR)
			NX2_LOGW(MEM, 3047, "interrupted shared writeback, fd=%d", fd);
		interrupted = 0;
		if (w <= 0) {
			NX2_LOGD(MEM, 3045, "shared object of inode %llu: write back through fd %d failed (%ld)",
				 (unsigned long long)o->ino, fd, w);
			return -1;
		}
		done += (uint64_t)w;
	}
	NX2_LOGD(MEM, 3043, "shared object of inode %llu: %llu bytes written back through fd %d",
		 (unsigned long long)o->ino, (unsigned long long)n, fd);
	return 1;
}

/* No descriptor is left. sh_write_fd makes sure that the name still means
 * the same file. Closing one also ends the task's POSIX locks on the file,
 * so this comes last: whoever holds a write lock has a descriptor. */
static int sh_write_path(struct shobj *o)
{
	int fd = o->path ? (int)lkl_sys_open(o->path, LKL_O_RDWR | LKL_O_NONBLOCK | LKL_O_NOFOLLOW | LKL_O_NOCTTY |
					     LKL_O_CLOEXEC, 0) : -1;
	if (fd < 0)
		return 0;
	int r = sh_write_fd(o, fd);
	lkl_sys_close(fd);
	return r;
}

/* writes a file-backed shared object back to its file: through a writable
 * descriptor of the calling task that refers to the same file (map, fill,
 * unmap, then seal or send), else by its name. hint: the descriptor the
 * mapping was made through, tried first. Until 0.6.4 the scan stopped at
 * the first descriptor of the inode even when that was a read-only one
 * (pwrite: EBADF): Firefox's shared string map then read back zeros and
 * ended in MOZ_RELEASE_ASSERT(mMagic == kSharedStringMapMagic).
 * 0: the file does not have the contents yet. */
static int sh_writeback(struct shobj *o, int hint)
{
	if (!o || (!o->dev && !o->ino) || o->sysv)
		return 1;
	if (sh_write_fd(o, hint) > 0)
		return 1;
	/* Shared mappings often outlive the fd (Wayland, PipeWire). Do not
	 * probe 1280 mostly closed descriptors per mapping while draining
	 * a desktop. /proc also finds sparse high-numbered duplicates. */
	long dir = lkl_sys_open("/proc/self/fd", LKL_O_RDONLY | LKL_O_DIRECTORY | LKL_O_CLOEXEC, 0);
	if (dir >= 0) {
		uint64_t buf[256];
		long n;
		int written = 0;
		while (!written && (n = lkl_sys_getdents64(dir, (void *)buf, sizeof(buf))) > 0) {
			for (long at = 0; at < n;) {
				struct lkl_linux_dirent64 *d = (void *)((char *)buf + at);
				at += d->d_reclen;
				if (d->d_name[0] == '.')
					continue;
				int fd = atoi(d->d_name);
				if (fd != dir && fd != hint && sh_write_fd(o, fd) > 0) {
					written = 1;
					break;
				}
			}
		}
		lkl_sys_close(dir);
		if (written)
			return 1;
		if (n == 0)
			goto by_name;
	}
	int misses = 0;
	for (int fd = 0; fd < 65536 && misses < 256; fd++) {
		if (fd == hint)
			continue;
		struct lkl_stat st;
		if (lkl_sys_fstat(fd, &st)) {
			/* past 1024: stop after a long run of unused numbers */
			if (fd >= 1024)
				misses++;
			continue;
		}
		misses = 0;
		if (sh_write_fd(o, fd) > 0)
			return 1;
	}
by_name:
	if (sh_write_path(o) > 0)
		return 1;
	NX2_LOGD(MEM, 3044, "shared object of inode %llu: no writable descriptor and no name, contents not written back",
		 (unsigned long long)o->ino);
	return 0;
}

/* ---- shared memory of System V: shmget, shmat, shmdt, shmctl ----
 * The kernel keeps the numbers, sizes and rights, but it cannot map a segment
 * for a program. The memory is one of our objects, found by the number (which
 * the kernel never gives out twice). Audacity looks this way for a copy of
 * itself, and crashed at the refusal, which it does not expect. */
#define SYSV_DEV UINT64_MAX
#define SYS_SHMCTL 195
struct sysv_ds { uint8_t perm[48]; uint64_t size, atime, dtime, ctime; int32_t cpid, lpid; uint64_t attached, unused[2]; };

static long shm_stat(int id, struct sysv_ds *ds)
{
	long a[6] = { id, 2 /* IPC_STAT */, (long)ds, 0, 0, 0 };
	memset(ds, 0, sizeof(*ds));
	return lkl_syscall(SYS_SHMCTL, a);
}

static struct shobj *shm_find(int id)   /* sh_lock held */
{
	struct shobj *o = shobjs;
	while (o && !(o->sysv && o->ino == (uint64_t)(uint32_t)id))
		o = o->next;
	return o;
}

long nx2_mm_shmat(struct nx2_proc *p, int id, uint64_t addr, int flags)
{
	struct sysv_ds ds;
	long r = shm_stat(id, &ds);
	if (r < 0)
		return r;
	if (addr || !ds.size)
		return -NX2_EINVAL;   /* at an address of its choice: nobody does that */
	uint64_t len = UP(ds.size, PAGE);
	nx2_mutex_lock(plock(p));
	nx2_mutex_lock(&sh_lock);
	struct shobj *o = shm_find(id);
	if (o) {
		o->refs++;
	} else if ((o = calloc(1, sizeof(*o)))) {
		o->addr = sh_mem(len);
		if (!o->addr) {
			free(o);
			o = NULL;
		} else {
			memset((void *)o->addr, 0, len);
			*o = (struct shobj){ .dev = SYSV_DEV, .ino = (uint32_t)id, .addr = o->addr, .cap = len, .refs = 1,
					     .sysv = 1, .next = shobjs };
			shobjs = o;
		}
	}
	nx2_mutex_unlock(&sh_lock);
	struct vma *v = o ? new_vma(o->addr, o->addr + len, NX2_VMA_SHARED,
				    flags & 010000 /* SHM_RDONLY */ ? L_PROT_READ : L_PROT_READ | L_PROT_WRITE) : NULL;
	if (v) {
		v->sh = o;
		v->sh_fd = -1;
		insert(p, v);
		publish(p, v->start, v->end);
	} else if (o) {
		sh_put(o);
	}
	nx2_mutex_unlock(plock(p));
	return v ? (long)o->addr : -NX2_ENOMEM;
}

long nx2_mm_shmdt(struct nx2_proc *p, uint64_t addr)
{
	uint64_t len = 0;
	nx2_mutex_lock(plock(p));
	for (struct vma *v = (struct vma *)p->vmas; v && !len; v = v->next)
		if (v->start == addr && v->kind == NX2_VMA_SHARED && v->sh && v->sh->sysv)
			len = v->end - v->start;
	nx2_mutex_unlock(plock(p));
	return len ? nx2_mm_munmap(p, addr, len) : -NX2_EINVAL;
}

/* after the kernel's part: how many have it attached, and its end */
long nx2_mm_shmctl(int id, int cmd, void *buf)
{
	long a[6] = { id, cmd, (long)buf, 0, 0, 0 };
	long r = lkl_syscall(SYS_SHMCTL, a);
	if (r < 0 || (cmd != 0 /* IPC_RMID */ && cmd != 2 /* IPC_STAT */))
		return r;
	struct shobj *gone = NULL;
	nx2_mutex_lock(&sh_lock);
	struct shobj *o = shm_find(id);
	if (cmd == 2) {
		((struct sysv_ds *)buf)->attached = o ? (uint64_t)o->refs : 0;
	} else if (o) {
		o->sysv = 2;
		if (!o->refs) {
			sh_unlink(o);
			gone = o;
		}
	}
	nx2_mutex_unlock(&sh_lock);
	if (gone)
		sh_free(gone);
	return r;
}

/* fd is about to be read by the kernel, which knows nothing of a stray: if
 * there is one for this file, its contents go there first. */
static int settle_one(int fd, const struct lkl_stat *st)      /* 1: there may be another one */
{
	nx2_mutex_lock(&sh_lock);
	struct shobj *o = shobjs;
	while (o && !(o->stray_since && o->dev == st->st_dev && o->ino == st->st_ino))
		o = o->next;
	uint64_t since = o ? o->stray_since : 0;
	if (o) {   /* ours while it is written; back in the list as it was if that fails */
		o->stray_since = 0;
		__atomic_store_n(&nx2_mm_strays, nx2_mm_strays - 1, __ATOMIC_RELEASE);
		o->refs = 1;
	}
	nx2_mutex_unlock(&sh_lock);
	if (!o)
		return 0;
	int done = sh_write_fd(o, fd);
	if (done <= 0) {   /* this descriptor is read-only; the file is not, unless it was sealed */
		char link[32];
		snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
		int w = (int)lkl_sys_open(link, LKL_O_RDWR | LKL_O_CLOEXEC, 0);
		if (w >= 0) {
			done = sh_write_fd(o, w);
			lkl_sys_close(w);
		}
	}
	nx2_mutex_lock(&sh_lock);
	if (done > 0) {
		o->unsaved = 0;
	} else if (o->refs == 1) {
		o->refs = 0;
		o->stray_since = since;
		__atomic_store_n(&nx2_mm_strays, nx2_mm_strays + 1, __ATOMIC_RELEASE);
		o = NULL;
	}
	nx2_mutex_unlock(&sh_lock);
	if (o)
		sh_put(o);
	return o != NULL;
}

void nx2_mm_settle(int fd)
{
	struct lkl_stat st;
	if (!__atomic_load_n(&nx2_mm_strays, __ATOMIC_ACQUIRE) || fd < 0 || lkl_sys_fstat(fd, &st))
		return;
	while (settle_one(fd, &st))
		;
}

/* As Linux: what is there is written back, and ENOMEM says that a part of the
 * range is not. The Java runtime asks page by page to find free memory. */
long nx2_mm_msync(struct nx2_proc *p, uint64_t addr, uint64_t len, int flags)
{
	enum { ASYNC = 1, INVALIDATE = 2, SYNC = 4 };
	if ((addr & (PAGE - 1)) || (flags & ~(ASYNC | INVALIDATE | SYNC)) || (flags & (ASYNC | SYNC)) == (ASYNC | SYNC))
		return -NX2_EINVAL;
	const uint64_t end = addr + UP(len, PAGE);
	if (end < addr || UP(len, PAGE) < len)
		return -NX2_ENOMEM;
	uint64_t at = addr;
	int hole = 0;
	nx2_mutex_lock(plock(p));
	for (struct vma *v = (struct vma *)p->vmas; v && at < end; v = v->next) {   /* in the order of their addresses */
		if (v->end <= at)
			continue;
		hole |= v->start > at;
		if (v->start >= end)
			break;
		if (v->kind == NX2_VMA_SHARED && v->sh)
			sh_writeback(v->sh, v->sh_fd);
		at = v->end;
	}
	nx2_mutex_unlock(plock(p));
	return hole || at < end ? -NX2_ENOMEM : 0;
}

static void drop_vma(struct nx2_proc *p, struct vma *v)
{
	switch (v->kind) {
	case NX2_VMA_SHARED:
		if (!v->sh) {   /* memory of the kernel: the device wants to know (binder) */
			nx2h_pages_limit(v->start, v->end - v->start, 0);
			long r = lkl_syscall(SYS_NX2_DEV_UNMAP, (long[6]){ (long)v->start, (long)(v->end - v->start) });
			if (r < 0 && r != -NX2_ENOSYS)
				NX2_LOGW(MEM, 3048, "pid %d: device unmap %#llx+%#llx: %ld", p->pid, (unsigned long long)v->start,
					 (unsigned long long)(v->end - v->start), r);
		}
		if (v->sh) {
			/* the last writable mapping goes: the file keeps the data, also
			 * while read-only mappings of it stay (decided under sh_lock;
			 * written while our reference keeps the object alive). The last
			 * mapping of all tries again if that failed, and only then: the
			 * file may have been changed by write() since. */
			int due = 0;
			nx2_mutex_lock(&sh_lock);
			if (v->sh_rw)
				due = --v->sh->rw_refs == 0;
			due |= v->sh->refs == 1 && v->sh->unsaved;
			if (due)
				v->sh->unsaved = 0;
			nx2_mutex_unlock(&sh_lock);
			v->sh_rw = 0;
			if (due && !sh_writeback(v->sh, v->sh_fd)) {
				nx2_mutex_lock(&sh_lock);
				v->sh->unsaved = 1;
				nx2_mutex_unlock(&sh_lock);
			}
			sh_put(v->sh);
		}
		break;
	case NX2_VMA_ANON:
	case NX2_VMA_FILE:
	case NX2_VMA_STACK:
		if (v->hb) {
			hb_put(v->hb);
			break;
		}
		nx2h_data_unmap(v->start, v->end - v->start);
		nx2_va_free(NX2_VA_DATA, v->start, v->end - v->start);
		break;
	case RESV:
		nx2_image_free(v->ready);
		if (v->va_hi > v->va_lo)
			nx2_va_free(NX2_VA_IMAGE, v->va_lo, v->va_hi - v->va_lo);
		break;
	case WDATA:
	case WDATA_JIT:
		if (!nx2h_image_unmap(v->start, v->stage, v->end - v->start)) {
			if (v->jit_area) {
				jit_unit_free(v->stage_block);
				atomic_fetch_sub(&jit_units, 1);
			} else {
				nx2h_stage_free(v->stage, v->end - v->start);
			}
			nx2_va_free(NX2_VA_IMAGE, v->start, v->end - v->start);
		} else {
			NX2_LOGE(MEM, 3054, "retaining mapped image data");
		}
		free(v->live);
		if (v->kind == WDATA_JIT) {
			free(v->jit_prot);
			if (!v->jit_area && p->jit_maps > 0)
				p->jit_maps--;
		}
		break;
	case NX2_VMA_IMAGE:
		if (v->se)
			se_put(v->se);
		else
			image_put(p, v->img);
		break;
	case LOW:
		nx2p_low_release(v->start, v->end - v->start, p->pid);
		break;
	}
}

long nx2_mm_munmap(struct nx2_proc *p, uint64_t addr, uint64_t len)
{
	if ((addr & (PAGE - 1)) || !len || len > UINT64_MAX - (PAGE - 1) || addr > UINT64_MAX - UP(len, PAGE))
		return -NX2_EINVAL;
	len = UP(len, PAGE);
	uint64_t end = addr + len;
	long n = 0;
	struct shobj *unmapped_sh[16];
	int n_unmapped_sh = 0, unused = 0;
	const struct shobj *exact = NULL;
	nx2_mutex_lock(plock(p));
	/* Parts of one file that a program maps one by one lie over each other
	 * here, elsewhere on Linux. The one that goes is that of this very range:
	 * PipeWire maps a buffer as a whole and in two overlapping halves, lost
	 * a half for the whole, and every sound left 0.4 MB behind. */
	const struct vma *before = addr ? near(p, addr - 1) : NULL;
	for (const struct vma *v = before ? before : (struct vma *)p->vmas; v && !exact && v->start <= addr; v = v->next)
		if (v->kind == NX2_VMA_SHARED && v->start == addr && v->end == end)
			exact = v->sh;
	for (struct vma **pp = place(p, addr); *pp && (*pp)->start < end;) {
		struct vma *v = *pp;
		if (v->end <= addr) {
			pp = &v->next;
			continue;
		}
		/* a fork child in its parent's memory: the parent's areas stay
		 * (their contents come back from the snapshot) */
		if (p->borrowed_by && (!v->born_borrowed || nx2_share_active(p))) {
			NX2_LOGD(MEM, 3032, "fork child: munmap of parent memory %#llx deferred", (unsigned long long)addr);
			pp = &v->next;
			continue;
		}
		int whole = addr <= v->start && end >= v->end;
		if (v->kind == NX2_VMA_SHARED) {
			if (!whole || (exact && v->sh == exact && (v->start != addr || v->end != end))) {
				/* part of a shared mapping: the object stays until the whole goes */
				pp = &v->next;
				continue;
			}
			/* In NX2Linux's single address space, two MAP_SHARED mmap() calls of
			 * the same (fd, off) in one process return the same VA (PipeWire's
			 * pw_mempool activation/ring buffers, Wayland shm pools). A single
			 * munmap() corresponds to ONE of those mmap() calls, so drop at most
			 * one VMA per shobj per munmap() instead of unmapping all aliases! */
			if (v->sh) {
				int seen = 0;
				for (int k = 0; k < n_unmapped_sh; k++)
					if (unmapped_sh[k] == v->sh) {
						seen = 1;
						break;
					}
				if (seen) {
					pp = &v->next;
					continue;
				}
				if (n_unmapped_sh < 16)
					unmapped_sh[n_unmapped_sh++] = v->sh;
				/* Aliases are indistinguishable by address. Drop a writable
				 * one first: a producer unmaps its writable view after filling
				 * it (and may close that descriptor), the read-only view stays
				 * (Firefox, compositor keymaps). Its write back then still
				 * finds the writable descriptor. */
				if (!v->sh_rw)
					for (struct vma *q = v->next; q && q->start == v->start; q = q->next)
						if (q->kind == NX2_VMA_SHARED && q->sh == v->sh && q->end == v->end && q->sh_rw) {
							int t_prot = v->prot, t_fd = v->sh_fd, t_bb = v->born_borrowed;
							uint64_t t_seq = v->born_seq;
							v->prot = q->prot; v->sh_fd = q->sh_fd; v->sh_rw = 1;
							v->born_borrowed = q->born_borrowed; v->born_seq = q->born_seq;
							q->prot = t_prot; q->sh_fd = t_fd; q->sh_rw = 0;
							q->born_borrowed = t_bb; q->born_seq = t_seq;
							break;
						}
			}
		}
		if (v->kind == NX2_VMA_IMAGE && !whole) {
			/* the image stays until its last area goes */
			uint64_t cs = addr > v->start ? addr : v->start, ce = end < v->end ? end : v->end;
			if (split_data(p, v, cs) || split_data(p, find(p, cs), ce)) {
				n = -NX2_ENOMEM;
				break;
			}
			const struct vma *part = find(p, cs);
			pp = place(p, cs);
			while (*pp != part)
				pp = &(*pp)->next;
			v = *pp;
		} else if (v->kind == WDATA || v->kind == WDATA_JIT) {
			if (!whole) {
				uint64_t cs = addr > v->start ? addr : v->start, ce = end < v->end ? end : v->end;
				if (v->kind == WDATA) {
					wdata_unuse(p, v, cs, ce, 1);
					unused = 1;
				} else if (!v->jit_area) {
					size_t np = (size_t)((v->end - v->start) / PAGE);
					size_t p0 = (size_t)((cs - v->start) / PAGE);
					size_t p1 = (size_t)((ce - v->start) / PAGE);
					for (size_t i = p0; i < p1 && i < 64; i++)
						v->jit_gone |= 1ULL << i;
					uint64_t all = np >= 64 ? ~0ULL : ((1ULL << np) - 1);
					if ((v->jit_gone & all) == all)
						whole = 1;
				}
				if (!whole) {
					pp = &v->next;
					continue;
				}
			}
		} else if (!whole) {
			/* partial unmap of data/reservation: split */
			uint64_t cs = addr > v->start ? addr : v->start, ce = end < v->end ? end : v->end;
			if (v->kind == RESV) {
				if (cs == v->start) {
					v->start = ce;
					nx2_image_free(v->ready);   /* it lay at the beginning */
					v->ready = NULL;
				} else if (ce == v->end) {
					v->end = cs;
				} else {
					struct vma *tail = new_vma(ce, v->end, RESV, 0);
					if (!tail) {
						n = -NX2_ENOMEM;
						break;
					}
					tail->lent = v->lent;
					if (v->lent) {   /* the addresses stay the bundle's */
						tail->va_lo = tail->va_hi = 0;
					} else {
						tail->va_lo = ce;
						tail->va_hi = v->va_hi;
						v->va_hi = ce;   /* the hole goes with this part */
					}
					v->end = cs;
					insert_part(p, tail, v);
				}
				resv_cut(v);
			} else if (v->kind == LOW) {
				struct vma *tail = NULL;
				if (cs != v->start && ce != v->end && !(tail = new_vma(ce, v->end, LOW, v->prot))) {
					n = -NX2_ENOMEM;
					break;
				}
				nx2p_low_release(cs, ce - cs, p->pid);
				if (cs == v->start)
					v->start = v->va_lo = ce;
				else if (ce == v->end)
					v->end = v->va_hi = cs;
				else {
					v->end = v->va_hi = cs;
					insert_part(p, tail, v);
				}
			} else {
				/* the tail first: a failed split must leave the pages mapped */
				struct vma *tail = NULL;
				if (cs != v->start && ce != v->end && !(tail = new_vma(ce, v->end, v->kind, v->prot))) {
					n = -NX2_ENOMEM;
					break;
				}
				if (!v->hb) {
					nx2h_data_unmap(cs, ce - cs);
					nx2_va_free(NX2_VA_DATA, cs, ce - cs);
				}
				/* host block: the part stays allocated until the block goes */
				if (cs == v->start)
					v->start = ce;
				else if (ce == v->end)
					v->end = cs;
				else {
					tail->discarded = v->discarded;
					tail->hb = v->hb;
					if (tail->hb)
						tail->hb->refs++;
					v->end = cs;
					insert_part(p, tail, v);
				}
			}
			pp = &v->next;
			continue;
		}
		*pp = v->next;
		drop_vma(p, v);
		vma_free(v);
	}
	if (unused)
		wdata_sweep(p);
	if (!n && !p->borrowed_by)
		unname(p, addr, end);
	publish(p, addr, end);
	nx2_mutex_unlock(plock(p));
	return n;
}

/* mprotect() inside an image. The host sets rights once, when it maps it.
 * Data of a library is writable there and stays so: what the program takes
 * away from itself (RELRO, bionic's WriteProtected) is noted for
 * /proc/self/maps, not enforced. Guests are no protection boundary, and
 * mapping the image again would cost milliseconds and take the code away from
 * other threads meanwhile. Rights the pages do not have are refused.
 * NX2_STRICT_RELRO=1 maps again for RELRO. */
static long image_protect(struct nx2_proc *p, struct vma *v, uint64_t a, uint64_t e, int prot)
{
	struct nx2_image *img = v->img;
	const int want = hprot(prot) | (prot & L_PROT_EXEC ? NX2H_PROT_X : 0), have = nx2_image_rights(img, a);
	if (img->shared || v->se)
		return want & ~(NX2H_PROT_R | (v->se ? NX2H_PROT_X : 0)) ? -NX2_EACCES : 0;
	if (want & ~have & (NX2H_PROT_W | NX2H_PROT_X)) {
		NX2_LOGW(CODE, 4105, "pid %d: %s: rights change inside image refused (+%#llx len %llu prot %d, has %d)", p->pid, img->path,
			 (unsigned long long)(a - img->bias), (unsigned long long)(e - a), prot, have);
		return -NX2_EACCES;
	}
	if (want == NX2H_PROT_R && (have & NX2H_PROT_W) && a == img->relro_lo && e == img->relro_hi) {
		int rc = nx2_image_protect(img, a, e - a, want);
		if (rc)
			return rc;
	}
	if (v->prot == prot || v->waits || (p->borrowed_by && !v->born_borrowed))
		return 0;
	if (split_data(p, v, a) || split_data(p, find(p, a), e))
		return -NX2_ENOMEM;
	find(p, a)->prot = prot;
	return 0;
}

/* Whether every page the program may use has at least those rights in the
 * system's own books. A page without them ends the game on the console, with
 * no word about which one it was; here it gets one before that. Returns how
 * many stretches are wrong. */
int nx2_mm_verify(struct nx2_proc *p, const char *when)
{
	int wrong = 0;
	nx2_mutex_lock(plock(p));
	for (const struct vma *v = (struct vma *)p->vmas; v; v = v->next)
		for (uint64_t a = v->start, b; a < v->end; a = b) {
			const unsigned want = page_rights(v, a);
			int have = 0;
			uint64_t end = v->end;
			for (b = a + PAGE; b < v->end && page_rights(v, b) == want; b += PAGE)
				;
			if (!want)
				continue;
			if (nx2h_page_state(a, &have, &end) == 0 && end < b)
				b = end;
			if (((want & NX2H_PAGES_R) && !(have & NX2H_PROT_R)) || ((want & NX2H_PAGES_W) && !(have & NX2H_PROT_W)))
				if (wrong++ < 20)
					NX2_LOGE(MEM, 3090, "pid %d after %s: %#llx-%#llx should have rights %u, the system says %d (kind %d, %s)", p->pid, when,
						 (unsigned long long)a, (unsigned long long)b, want, have, v->kind,
						 v->kind == NX2_VMA_IMAGE ? v->img->path : "data");
		}
	nx2_mutex_unlock(plock(p));
	return wrong;
}

long nx2_mm_mprotect(struct nx2_proc *p, uint64_t addr, uint64_t len, int prot)
{
	if ((addr & (PAGE - 1)) || len > UINT64_MAX - (PAGE - 1) || addr > UINT64_MAX - UP(len, PAGE) ||
	    (prot & ~(7 | 8 /* PROT_SEM */ | 0x03000000 /* PROT_GROWSDOWN, PROT_GROWSUP */)))
		return -NX2_EINVAL;
	prot &= 7;
	len = UP(len, PAGE);
	long ret = 0;
	nx2_mutex_lock(plock(p));
	for (uint64_t a = addr; a < addr + len;) {
		struct vma *v = find(p, a);
		if (!v) {
			ret = -NX2_ENOMEM;
			break;
		}
		uint64_t e = v->end < addr + len ? v->end : addr + len;
		switch (v->kind) {
		case NX2_VMA_IMAGE:
			ret = image_protect(p, v, a, e, prot);
			break;
		case RESV:
			if (prot) {
				ret = resv_commit(p, v, a, e - a);
				if (!ret && hprot(prot) != (NX2H_PROT_R | NX2H_PROT_W))
					NX2_LOGD(MEM, 3025, "reservation data stays RW (prot %d)", prot);
			}
			break;
		case WDATA:
			if (prot & L_PROT_EXEC)
				ret = -NX2_EACCES;
			else if (prot)
				wdata_use(v, a, UP(e, PAGE), 0);
			/* RW-only image: R or none requests keep RW (no rights change
			 * inside RO images); reported at debug level */
			break;
		case WDATA_JIT:
			ret = jit_protect_vma(p, v, a, e, prot);
			break;
		case LOW:
			if (prot & L_PROT_EXEC) {
				NX2_LOGW(MEM, 3026, "pid %d: mprotect PROT_EXEC on low-4GiB data refused (JIT)", p->pid);
				ret = -NX2_EACCES;
			} else if (v->prot == prot) {
				break;
			} else if (split_data(p, v, a) || (v = find(p, a)) == NULL || split_data(p, v, e) ||
				   views_keep(p, v)) {
				ret = -NX2_ENOMEM;
			} else if (!prot) {
				nx2p_low_decommit(a, e - a);
				v->prot = 0;
			} else if (nx2p_low_commit(a, e - a)) {
				NX2_LOGW(MEM, 3084, "pid %d: low-4GiB mprotect commit %#llx+%#llx failed", p->pid,
					 (unsigned long long)a, (unsigned long long)(e - a));
				ret = -NX2_ENOMEM;
			} else {
				v->prot = prot;
			}
			break;
		case NX2_VMA_SHARED:
			/* shared by every mapper: its pages stay RW for all of them */
			if (prot & L_PROT_EXEC) {
				ret = -NX2_EACCES;
			} else {
				/* made writable later: written back like a writable mapping
				 * (never uncounted by PROT_READ: what was written stays due) */
				if ((prot & L_PROT_WRITE) && v->sh && !v->sh_rw) {
					nx2_mutex_lock(&sh_lock);
					v->sh->rw_refs++;
					v->sh->unsaved = 1;
					nx2_mutex_unlock(&sh_lock);
					v->sh_rw = 1;
				}
				v->prot = prot;
			}
			break;
		default:
			if (prot & L_PROT_EXEC) {
				NX2_LOGW(MEM, 3026, "mprotect PROT_EXEC on data refused (JIT)");
				ret = -NX2_EACCES;
			} else if (v->prot == prot) {
				break;   /* nothing changes (also no split) */
			} else if (split_data(p, v, a) || (v = find(p, a)) == NULL || split_data(p, v, e) ||
				   views_keep(p, v)) {
				ret = -NX2_ENOMEM;
			} else if (v->hb && v->hb->ro && !(prot & L_PROT_WRITE)) {
				v->prot = prot;   /* the pages stay readable for the others */
			} else if (ro_own(p, v->hb) || hb_reclaim(v->hb) || nx2h_data_protect(a, e - a, hprot(prot))) {
				ret = -NX2_ENOMEM;
			} else {
				v->prot = prot;   /* exactly [a, e) after the splits */
				v->discarded = 0;
			}
		}
		if (ret)
			break;
		a = e;
	}
	publish(p, addr, addr + len);
	nx2_mutex_unlock(plock(p));
	return ret;
}

long nx2_mm_nursery_reserve(struct nx2_proc *p)
{
	long r = nx2_mm_mmap(p, 0, NX2_NURSERY_BYTES, 0, L_MAP_PRIVATE | L_MAP_ANONYMOUS, -1, 0);
	return r < 0 ? 0 : r;
}

/* MarkPagesInUseHard returns bool. Already writable GC chunks need no
 * change. A nursery RESV grows in 2 MiB WDATA pieces before first use. */
int nx2_mm_gc_commit(struct nx2_proc *p, uint64_t addr, uint64_t len)
{
	return len && !((addr | len) & (PAGE - 1)) && addr <= UINT64_MAX - len &&
	       !nx2_mm_mprotect(p, addr, len, L_PROT_READ | L_PROT_WRITE);
}

long nx2_mm_brk(struct nx2_proc *p, uint64_t addr)
{
	if (!p->brk_start)
		return 0;   /* no break area (host-placed data): glibc falls back to mmap */
	nx2_mutex_lock(plock(p));
	if (addr < p->brk_start || addr > p->brk_start + (1ULL << 30)) {
		uint64_t cur = p->brk_cur;
		nx2_mutex_unlock(plock(p));
		return (long)cur;
	}
	uint64_t need = UP(addr, TWO_MB);
	if (need > p->brk_end) {
		if (commit_data(p->brk_end, need - p->brk_end, L_PROT_READ | L_PROT_WRITE)) {
			uint64_t cur = p->brk_cur;
			nx2_mutex_unlock(plock(p));
			return (long)cur;   /* Linux: brk returns the old break on failure */
		}
		p->brk_end = need;
	}
	p->brk_cur = addr;
	publish(p, p->brk_start, p->brk_end);
	nx2_mutex_unlock(plock(p));
	return (long)addr;
}

long nx2_mm_madvise(struct nx2_proc *p, uint64_t addr, uint64_t len, int advice)
{
	if (advice != L_MADV_DONTNEED)
		return 0;   /* hints */
	/* Writable pages stay accessible without a fault. A GC range may
	 * span multiple WDATA commits. Never zero outside the rounded range. */
	if ((addr & (PAGE - 1)) || len > UINT64_MAX - (PAGE - 1) || addr > UINT64_MAX - UP(len, PAGE))
		return -NX2_EINVAL;
	uint64_t end = addr + UP(len, PAGE);
	nx2_mutex_lock(plock(p));
	for (struct vma *v = (struct vma *)p->vmas; v && v->start < end; v = v->next) {
		if (v->end <= addr || !(v->prot & L_PROT_WRITE) ||
		    !(v->kind == NX2_VMA_ANON || v->kind == NX2_VMA_STACK || v->kind == WDATA || v->kind == LOW))
			continue;
		uint64_t lo = v->start > addr ? v->start : addr, hi = v->end < end ? v->end : end;
		if (v->kind == LOW)
			nx2p_low_zero(lo, hi - lo);
		else
			memset((void *)lo, 0, hi - lo);
	}
	nx2_mutex_unlock(plock(p));
	return 0;
}

/* Memory that can be read lies everywhere from a on. The lock of p is held. */
static int readable(struct nx2_proc *p, uint64_t a, uint64_t len)
{
	for (const uint64_t end = a + len; a < end;) {
		const struct vma *v = find(p, a);
		if (!v || v->kind != NX2_VMA_ANON || !(v->prot & L_PROT_READ))
			return 0;
		a = v->end;
	}
	return 1;
}

/* Nothing here can be moved: the bytes go to the new place, the old one is
 * given back. Over memory that is there already they go straight over the old
 * ones. On Linux the new pages take their place in one step, and bionic counts
 * on it: its linker renews the table for control flow checks this way at each
 * dlopen, while all other threads look into it. New memory is empty at first,
 * and whoever met the page in that moment was ended by "brk 0x5502" (a video app). */
static long mremap_copy(struct nx2_proc *p, uint64_t old, uint64_t oldlen, uint64_t to, uint64_t newlen, int prot, int keep)
{
	const uint64_t n = oldlen < newlen ? oldlen : newlen;
	nx2_mutex_lock(plock(p));
	const int over = to && n == newlen && readable(p, to, newlen);
	nx2_mutex_unlock(plock(p));
	long r = over && !nx2_mm_mprotect(p, to, newlen, L_PROT_READ | L_PROT_WRITE) ? (long)to :
		 nx2_mm_mmap(p, to, newlen, L_PROT_READ | L_PROT_WRITE, L_MAP_PRIVATE | L_MAP_ANONYMOUS | (to ? L_MAP_FIXED : 0), -1, 0);
	if (r < 0)
		return r;
	if (!(prot & L_PROT_READ) && nx2_mm_mprotect(p, old, oldlen, L_PROT_READ | prot)) {
		nx2_mm_munmap(p, (uint64_t)r, newlen);
		return -NX2_ENOMEM;
	}
	memcpy((void *)r, (void *)old, n);
	if (prot != (L_PROT_READ | L_PROT_WRITE))
		nx2_mm_mprotect(p, (uint64_t)r, newlen, prot);
	if (keep)   /* MREMAP_DONTUNMAP: the old range stays, empty */
		nx2_mm_mmap(p, old, oldlen, prot, L_MAP_PRIVATE | L_MAP_ANONYMOUS | L_MAP_FIXED, -1, 0);
	else
		nx2_mm_munmap(p, old, oldlen);
	return r;
}

long nx2_mm_mremap(struct nx2_proc *p, uint64_t old, uint64_t oldlen, uint64_t newlen, int flags, uint64_t newaddr)
{
	const int fixed = flags & L_MREMAP_FIXED, keep = flags & L_MREMAP_DONTUNMAP;
	if ((flags & ~(L_MREMAP_MAYMOVE | L_MREMAP_FIXED | L_MREMAP_DONTUNMAP)) || ((fixed || keep) && !(flags & L_MREMAP_MAYMOVE)) ||
	    (old & (PAGE - 1)) || (fixed && (newaddr & (PAGE - 1))) || !newlen || newlen > UINT64_MAX - (PAGE - 1) || oldlen > UINT64_MAX - (PAGE - 1))
		return -NX2_EINVAL;
	oldlen = UP(oldlen, PAGE);
	newlen = UP(newlen, PAGE);
	if (old > UINT64_MAX - oldlen || (keep && newlen != oldlen))
		return -NX2_EINVAL;
	if (fixed && (newaddr > UINT64_MAX - newlen || (newaddr < old + oldlen && old < newaddr + newlen)))
		return -NX2_EINVAL;
	if (!fixed && !keep && newlen <= oldlen) {
		if (newlen < oldlen)
			nx2_mm_munmap(p, old + newlen, oldlen - newlen);
		return (long)old;
	}
	if (!(flags & L_MREMAP_MAYMOVE))
		return -NX2_ENOMEM;
	nx2_mutex_lock(plock(p));
	struct vma *v = find(p, old);
	int prot = v ? v->prot : 0;
	/* one area, as Linux wants it; the bionic linker moves a page it has
	 * prepared over its table for control flow checks this way */
	/* Linux joins neighbours that became equal again, bionic counts on it: it
	 * makes a page of its list of exit handlers writable and read-only again */
	uint64_t end = v ? v->end : 0;
	for (struct vma *n; v && v->kind == NX2_VMA_ANON && end - old < oldlen; end = n->end)
		if (!(n = find(p, end)) || n->start != end || n->prot != prot || n->kind != v->kind)
			break;
	int ok = v && (prot || fixed) && oldlen && oldlen <= end - old &&
		 (v->kind == NX2_VMA_ANON || v->kind == NX2_VMA_FILE || v->kind == LOW);
	nx2_mutex_unlock(plock(p));
	if (!ok)
		return v ? -NX2_EINVAL : -NX2_EFAULT;
	return mremap_copy(p, old, oldlen, fixed ? newaddr : 0, newlen, prot, keep);
}

/* an image the runtime mapped itself (program and interpreter at exec) */
int nx2_mm_add_image(struct nx2_proc *p, struct nx2_image *img)
{
	nx2_mutex_lock(plock(p));
	struct vma *areas = image_areas(img, 0, UINT64_MAX);
	if (!areas) {
		NX2_LOGE(MEM, 3013, "no memory for the vma of an image");
		nx2_mutex_unlock(plock(p));
		return -NX2_ENOMEM;
	}
	struct origin o = { .dev = img->file_dev, .ino = img->file_ino };
	snprintf(o.path, sizeof(o.path), "%s", img->path);
	insert_image(p, areas, &o);
	struct mm *m = mm_of(p);
	if (m && nx2_elf_image(img)->bionic)
		m->bionic = 1;
	publish(p, DOWN(img->lo, PAGE), UP(img->hi, PAGE));
	nx2_mutex_unlock(plock(p));
	return 0;
}

uint64_t nx2_mm_alloc_data(struct nx2_proc *p, uint64_t len, int kind)
{
	long a = nx2_mm_mmap(p, 0, len, L_PROT_READ | L_PROT_WRITE, L_MAP_PRIVATE | L_MAP_ANONYMOUS, -1, 0);
	if (a < 0)
		return 0;
	nx2_mutex_lock(plock(p));
	struct vma *v = find(p, (uint64_t)a);
	if (v)
		v->kind = kind;
	nx2_mutex_unlock(plock(p));
	return (uint64_t)a;
}

/* Everything of a process' memory goes (exit, execve). */
void nx2_mm_free_all(struct nx2_proc *p)
{
	nx2_mutex_lock(plock(p));
	struct vma *v = (struct vma *)p->vmas;
	for (const struct vma *q = v; q; q = q->next)
		nx2h_pages_clear(q->start, q->end - q->start, nx2_mm_id(p));
	if (p->brk_end > p->brk_start)
		nx2h_pages_clear(p->brk_start, p->brk_end - p->brk_start, nx2_mm_id(p));
	p->vmas = NULL;
	while (v) {
		struct vma *n = v->next;
		drop_vma(p, v);
		vma_free(v);
		v = n;
	}
	if (p->brk_end > p->brk_start)
		nx2h_data_unmap(p->brk_start, p->brk_end - p->brk_start);
	if (p->brk_start)
		nx2_va_free(NX2_VA_DATA, p->brk_start, 1ULL << 30);   /* none when the host places data */
	p->brk_start = p->brk_cur = p->brk_end = 0;
	p->images = NULL;
	p->has_tramp = 0;
	p->env_buf = 0;
	p->env_used = p->env_cap = 0;
	struct mm *m = (struct mm *)(uintptr_t)p->mmap_hint;
	if (m)
		nx2_labels_clear(&m->labels);
	if (m)
		prep_free(m);
	free(m);
	p->mmap_hint = 0;
	nx2_mutex_unlock(plock(p));
}

/* fork by snapshot: the writable memory of p, copied aside */
struct snap_piece { uint64_t addr, len; void *copy; };
struct snap_live { uint64_t start, end; uint32_t nlive; uint8_t *live; struct snap_live *next; };   /* a WDATA piece */
/* A data range somebody else has changed since, as it was; no two overlap.
 * Pages that could not be written are in no piece: their contents are here,
 * 64 KiB at most (no copy: zero, or they are in the pieces). */
struct snap_was { uint64_t start, end; int prot, kind, discarded; void *copy; struct snap_was *next; };
struct snapshot {
	int n, cap;
	struct snap_piece *v;
	struct snap_live *w;
	struct snap_was *was;
	struct snapshot *next;       /* the other saved views of this memory (its owner's views) */
	uint64_t bytes;
	struct nx2_proc *p;
	uint64_t brk_cur, brk_end, seq;
};

/* Large, mostly empty stacks must not require contiguous shadow allocations.
 * A NULL copy denotes a zero extent, which must be cleared on restore. */
static const unsigned char snap_zero[65536];

static int snap_add_piece(struct snapshot *s, uint64_t a, uint64_t len)
{
	if (!len)
		return 0;
	if (s->n == s->cap) {
		int cap = s->cap ? s->cap * 2 : 32;
		void *nv = realloc(s->v, (size_t)cap * sizeof(*s->v));
		if (!nv)
			return -1;
		s->v = nv;
		s->cap = cap;
	}
	void *c = NULL;
	if (memcmp((void *)a, snap_zero, len)) {
		c = malloc(len);
		if (!c)
			return -1;
		memcpy(c, (void *)a, len);
		s->bytes += len;
	}
	s->v[s->n++] = (struct snap_piece){ a, len, c };
	return 0;
}

static int snap_add(struct snapshot *s, uint64_t a, uint64_t len)
{
	while (len) {
		uint64_t n = len < sizeof(snap_zero) ? len : sizeof(snap_zero);
		if (snap_add_piece(s, a, n))
			return -1;
		a += n;
		len -= n;
	}
	return 0;
}

/* the live pages of v as they are now */
static int snap_save_live(struct snapshot *s, const struct vma *v)
{
	size_t map = ((v->end - v->start) / PAGE + 7) / 8;
	struct snap_live *w = malloc(sizeof(*w) + map);
	if (!w)
		return -1;
	*w = (struct snap_live){ v->start, v->end, v->nlive, (uint8_t *)(w + 1), s->w };
	memcpy(w->live, v->live, map);
	s->w = w;
	return 0;
}

/* Every piece gets the live pages of this view back; one that did not exist
 * then has none. Lock held. */
static void snap_restore_live(struct nx2_proc *p, struct snapshot *s)
{
	for (struct vma *v = (struct vma *)p->vmas; v; v = v->next) {
		if (v->kind != WDATA)
			continue;
		struct snap_live *w = s->w;
		while (w && (w->start != v->start || w->end != v->end))
			w = w->next;
		size_t map = ((v->end - v->start) / PAGE + 7) / 8;
		if (w)
			memcpy(v->live, w->live, map);
		else
			memset(v->live, 0, map);
		v->nlive = w ? w->nlive : 0;
		wdata_idle(v);
	}
}

static void snap_free_live(struct snapshot *s)
{
	while (s->w) {
		struct snap_live *w = s->w;
		s->w = w->next;
		free(w);
	}
}

static void snap_restore_part(const struct snap_piece *v, uint64_t a, uint64_t e)
{
	if (v->copy)
		memcpy((void *)a, (const char *)v->copy + (a - v->addr), e - a);
	else
		memset((void *)a, 0, e - a);
}

/* v is about to get other rights or contents. Fork relatives take turns in
 * this memory (rt/proc/share.c), and to the others v stays what it is: every
 * saved view that knows v gets the present state, once. Until 0.5.5 the parent
 * kept what its child had done: it faulted, or lost up to 64 KiB. Lock held. */
static int views_keep(struct nx2_proc *p, const struct vma *v)
{
	uint64_t len = v->end - v->start;
	int contents = !(v->prot & L_PROT_WRITE) && !v->discarded && !(v->kind == LOW && !v->prot), opened = 0;
	for (struct snapshot *s = p->views; s; s = s->next) {
		if (v->born_seq > s->seq)
			continue;
		for (uint64_t c = v->start, e; c < v->end; c = e) {
			struct snap_was *w = s->was;
			e = contents && v->end - c > sizeof(snap_zero) ? c + sizeof(snap_zero) : v->end;
			for (; w && !(w->start <= c && c < w->end); w = w->next)
				if (w->start > c && w->start < e)
					e = w->start;
			if (w) {
				e = w->end;
				continue;
			}
			if (contents && !(v->prot & L_PROT_READ) && v->kind != LOW && !opened) {
				if (nx2h_data_protect(v->start, len, NX2H_PROT_R))
					return -NX2_ENOMEM;
				opened = 1;
			}
			int filled = contents && memcmp((void *)c, snap_zero, e - c);
			void *copy = filled ? malloc(e - c) : NULL;
			if ((filled && !copy) || !(w = malloc(sizeof(*w)))) {
				free(copy);
				if (opened)
					nx2h_data_protect(v->start, len, 0);
				return -NX2_ENOMEM;
			}
			if (copy)
				memcpy(copy, (void *)c, e - c);
			*w = (struct snap_was){ c, e, v->prot, v->kind, v->discarded, copy, s->was };
			s->was = w;
		}
	}
	return 0;
}

/* One changed area of a view back to how it was; what the pieces hold comes
 * after this. The views of the others learn of it. The one copy of a program
 * file for all processes never changes. Lock held. */
static int was_put_back(struct nx2_proc *p, struct vma *v, const struct snap_was *w)
{
	uint64_t len = v->end - v->start;
	const void *copy = w->copy ? (const char *)w->copy + (v->start - w->start) : (const void *)snap_zero;
	if (v->kind == LOW) {
		int contents = !(w->prot & L_PROT_WRITE) && w->prot != 0;
		if (v->prot == w->prot && (!contents || !memcmp((void *)v->start, copy, len)))
			return 0;
		if (views_keep(p, v))
			return -1;
		if (!w->prot) {
			nx2p_low_decommit(v->start, len);
		} else {
			if (nx2p_low_commit(v->start, len))
				return -1;
			if (contents)
				memcpy((void *)v->start, copy, len);
		}
		v->prot = w->prot;
		return 0;
	}
	int writable = v->prot & w->prot & L_PROT_WRITE, common = v->hb && v->hb->ro;
	int contents = !(w->prot & L_PROT_WRITE) && !w->discarded;
	if (v->prot == w->prot && v->discarded == w->discarded &&
	    (v->discarded || (contents && (v->prot & L_PROT_READ) && !memcmp((void *)v->start, copy, len))))
		return 0;   /* the same for both */
	if (!writable && !common) {
		if (views_keep(p, v) || hb_reclaim(v->hb) || nx2h_data_protect(v->start, len, NX2H_PROT_R | NX2H_PROT_W))
			return -1;
		if (contents)
			memcpy((void *)v->start, copy, len);
		else if (w->discarded)
			memset((void *)v->start, 0, len);
		if (hprot(w->prot) != (NX2H_PROT_R | NX2H_PROT_W) && nx2h_data_protect(v->start, len, hprot(w->prot)))
			return -1;
	}
	v->prot = w->prot;
	v->kind = w->kind;
	v->discarded = w->discarded;
	return 0;
}

/* everything of s goes back in place; lock held */
static void snap_put_back(struct nx2_proc *p, struct snapshot *s)
{
	struct vma *v;
	for (struct snap_was *w = s->was; w; w = w->next)
		for (uint64_t at = w->start; at < w->end && (v = find(p, at)); at = v->end)
			if ((v->kind != NX2_VMA_ANON && v->kind != NX2_VMA_FILE && v->kind != NX2_VMA_STACK && v->kind != LOW) ||
			    split_data(p, v, at) || !(v = find(p, at)) || split_data(p, v, w->end) ||
			    was_put_back(p, v, w)) {
				NX2_LOGW(MEM, 3034, "swap: %#llx-%#llx keeps what another process made of it",
					 (unsigned long long)at, (unsigned long long)w->end);
				break;
			}
	for (int i = 0; i < s->n; i++) {
		const struct snap_piece *q = &s->v[i];
		uint64_t end = q->addr + q->len;
		if (p->brk_end > p->brk_start && q->addr >= p->brk_start && end <= p->brk_end) {
			snap_restore_part(q, q->addr, end);   /* committed up to brk_end, never shrinks */
			continue;
		}
		for (uint64_t c = q->addr, e; c < end; c = e) {
			v = find(p, c);
			e = v && v->end < end ? v->end : end;
			if (v && v->kind == WDATA_JIT) {
				/* A page of code: written by the one process that runs it, and
				 * complete once it is executable. */
				e = c + PAGE;
				if (v->jit_prot && (v->jit_prot[(c - v->start) / PAGE] & L_PROT_WRITE))
					snap_restore_part(q, c, e);
			} else if (v && ((v->kind == NX2_VMA_IMAGE && (nx2_image_rights(v->img, c) & NX2H_PROT_W)) || v->kind == WDATA ||
					 (v->prot & L_PROT_WRITE))) {
				snap_restore_part(q, c, e);
			} else {
				NX2_LOGW(MEM, 3033, "swap: %#llx+%llu no longer writable, view not restored there",
					 (unsigned long long)c, (unsigned long long)(e - c));
			}
		}
	}
}

static void snap_free(struct snapshot *s)
{
	for (int i = 0; i < s->n; i++)
		free(s->v[i].copy);
	while (s->was) {
		struct snap_was *w = s->was;
		s->was = w->next;
		free(w->copy);
		free(w);
	}
	snap_free_live(s);
	free(s->v);
	free(s);
}

/* s is no longer a view others have to respect. Lock held. */
static void snap_unlink(struct nx2_proc *p, struct snapshot *s)
{
	for (struct snapshot **q = (struct snapshot **)&p->views; *q; q = &(*q)->next)
		if (*q == s) {
			*q = s->next;
			return;
		}
}

void *nx2_mm_snapshot(struct nx2_proc *p)
{
	struct snapshot *s = calloc(1, sizeof(*s));
	if (!s)
		return NULL;
	s->p = p;
	s->brk_cur = p->brk_cur;
	s->brk_end = p->brk_end;
	s->seq = __atomic_load_n(&vma_seq, __ATOMIC_RELAXED);
	uint64_t t0 = nx2h_monotonic_ns();
	nx2_mutex_lock(plock(p));
	int ok = 1;
	for (struct vma *v = (struct vma *)p->vmas; v && ok; v = v->next) {
		switch (v->kind) {
		case NX2_VMA_ANON: case NX2_VMA_FILE: case NX2_VMA_STACK: case LOW:
			if (v->prot & L_PROT_WRITE)
				ok = !snap_add(s, v->start, v->end - v->start);
			break;
		case WDATA:
			ok = !snap_save_live(s, v);
			for (size_t i = 0, j, np = (v->end - v->start) / PAGE; i < np && ok; i = j) {
				j = bits_run(v->live, i, np);
				if (bit_get(v->live, i))
					ok = !snap_add(s, v->start + i * PAGE, (j - i) * PAGE);
			}
			break;
		case WDATA_JIT:
			if (v->jit_prot) {
				size_t np = (size_t)((v->end - v->start) / PAGE);
				for (size_t i = 0; i < np && ok; ) {
					if (!(v->jit_prot[i] & L_PROT_WRITE)) {
						i++;
						continue;
					}
					size_t j = i + 1;
					while (j < np && (v->jit_prot[j] & L_PROT_WRITE))
						j++;
					ok = !snap_add(s, v->start + (uint64_t)i * PAGE, (uint64_t)(j - i) * PAGE);
					i = j;
				}
			}
			break;
		case NX2_VMA_IMAGE:   /* each area lies in one range of the image */
			if (!v->waits && !v->se && (nx2_image_rights(v->img, v->start) & NX2H_PROT_W))
				ok = !snap_add(s, v->start, v->end - v->start);
			break;
		}
	}
	if (ok && p->brk_end > p->brk_start)
		ok = !snap_add(s, p->brk_start, p->brk_end - p->brk_start);
	if (ok) {
		s->next = p->views;
		p->views = s;
	}
	nx2_mutex_unlock(plock(p));
	if (!ok) {
		NX2_LOGW(MEM, 3030, "fork snapshot of pid %d failed (%llu KiB)", p->pid, (unsigned long long)(s->bytes >> 10));
		snap_free(s);   /* never restore a partial snapshot */
		return NULL;
	}
	NX2_LOGD(MEM, 3031, "fork snapshot pid %d: %d pieces, %llu KiB, %.2f ms", p->pid, s->n,
		 (unsigned long long)(s->bytes >> 10), (nx2h_monotonic_ns() - t0) / 1e6);
	return s;
}

/* Restore against the current owner of the saved mappings. After exec,
 * the original process may have a different address space view. */
void nx2_mm_swap_restore(struct nx2_proc *p, void *sp)
{
	struct snapshot *s = sp;
	nx2_mutex_lock(plock(p));
	snap_unlink(p, s);
	p->brk_cur = s->brk_cur;
	snap_restore_live(p, s);
	snap_put_back(p, s);
	publish_all(p);
	nx2_mutex_unlock(plock(p));
	snap_free(s);
}

void nx2_mm_swap_free(void *sp)
{
	struct snapshot *s = sp;
	nx2_mutex_lock(plock(s->p));
	snap_unlink(s->p, s);
	nx2_mutex_unlock(plock(s->p));
	snap_free(s);
}

/* the memory of one owner, with the views saved of it, goes to another */
void nx2_mm_views_move(struct nx2_proc *from, struct nx2_proc *to)
{
	to->views = from->views;
	from->views = NULL;
	for (struct snapshot *s = to->views; s; s = s->next)
		s->p = to;
}

void nx2_mm_restore(void *sp)
{
	struct snapshot *s = sp;
	struct nx2_proc *p = s->p;
	/* what the child made in the parent's memory goes */
	nx2_mutex_lock(plock(p));
	snap_unlink(p, s);
	for (struct vma **pp = (struct vma **)&p->vmas; *pp;) {
		struct vma *v = *pp;
		if (v->born_borrowed && v->born_seq > s->seq) {
			*pp = v->next;
			drop_vma(p, v);
			vma_free(v);
		} else {
			pp = &v->next;
		}
	}
	p->brk_cur = s->brk_cur;   /* committed brk pages beyond stay committed */
	snap_restore_live(p, s);
	snap_put_back(p, s);
	publish_all(p);
	nx2_mutex_unlock(plock(p));
	snap_free(s);
}

/* /proc/<pid>/maps text of a process: LKL's procfs knows nothing of the
 * guest's memory (the runtime maps it), so its maps file is empty. glibc's
 * pthread_getattr_np() looks for the main thread's stack there (the line
 * that contains __libc_stack_end, its end and the end of the line before);
 * without it the call fails, and Firefox's JavaScript engine then aborts
 * with a write to address 0 - which ends the whole runtime. Lines in address
 * order without overlaps, as Linux writes them; file names for program and
 * library images, [heap] for brk, [stack] for the main stack. Returns the
 * length of *out (malloc'd, caller frees) or a negative errno. */
struct maps_text { char *buf; size_t len, cap; uint64_t prev; int err; };

static void maps_line(struct maps_text *m, uint64_t s, uint64_t e, int prot, int shared, const char *name)
{
	if (s < m->prev)
		s = m->prev;   /* reservations and the pieces inside them */
	if (s >= e || m->err)
		return;
	size_t need = 96 + strlen(name);
	if (m->cap - m->len < need) {
		size_t nc = m->cap * 2 + need;
		char *nb = realloc(m->buf, nc);
		if (!nb) {
			m->err = 1;
			return;
		}
		m->buf = nb;
		m->cap = nc;
	}
	int n = snprintf(m->buf + m->len, m->cap - m->len, "%llx-%llx %c%c%c%c 00000000 00:00 0%s%s\n",
			 (unsigned long long)s, (unsigned long long)e, prot & L_PROT_READ ? 'r' : '-',
			 prot & L_PROT_WRITE ? 'w' : '-', prot & L_PROT_EXEC ? 'x' : '-', shared ? 's' : 'p',
			 *name ? "                          " : "", name);
	if (n > 0 && (size_t)n < m->cap - m->len)
		m->len += (size_t)n;
	m->prev = e;
}

long nx2_mm_maps_text(struct nx2_proc *p, char **out)
{
	struct maps_text m = { malloc(16384), 0, 16384, 0, 0 };
	if (!m.buf)
		return -NX2_ENOMEM;
	nx2_mutex_lock(plock(p));
	uint64_t heap_lo = p->brk_start, heap_hi = UP(p->brk_cur, PAGE);
	int heap = heap_hi > heap_lo;
	for (struct vma *v = (struct vma *)p->vmas; v; v = v->next) {
		if (heap && v->start >= heap_lo) {
			maps_line(&m, heap_lo, heap_hi, L_PROT_READ | L_PROT_WRITE, 0, "[heap]");
			heap = 0;
		}
		const char *name = "";
		int prot = v->prot;
		if (v->kind == NX2_VMA_IMAGE && v->img)
			name = v->img->path;
		else if (v->kind == NX2_VMA_STACK)
			name = "[stack]";
		else if (v->kind == RESV)
			prot = 0;
		maps_line(&m, v->start, v->end, prot, v->kind == NX2_VMA_SHARED, name);
	}
	if (heap)
		maps_line(&m, heap_lo, heap_hi, L_PROT_READ | L_PROT_WRITE, 0, "[heap]");
	nx2_mutex_unlock(plock(p));
	if (m.err) {
		free(m.buf);
		return -NX2_ENOMEM;
	}
	*out = m.buf;
	return (long)m.len;
}

/* memory of one process by kind (diagnostics: which programs fill the
 * budget): code images incl. their data, data areas, reserved image-window
 * data, shared objects (counted for every mapper) */
static int mm_usage_gather(struct nx2_proc *p, uint64_t *images, uint64_t *data, int *nimages, int trylock)
{
	uint64_t discarded = 0;
	uint64_t im = 0, d = 0, wdata = 0, wfree = 0, stack = 0, shared = 0, anon = 0, file = 0, rof = 0, hsum[5] = { 0 }, tops[8] = { 0 };
	int topc[8] = { 0 };
	int n = 0, nw = 0, hist[5] = { 0 };
	if (trylock) {
		if (!nx2_mutex_trylock(plock(p)))
			return -1;
	} else {
		nx2_mutex_lock(plock(p));
	}
	uint64_t brk = p->brk_end - p->brk_start;
	uint64_t reserved = p->brk_start ? (1ULL << 30) - brk : 0;
	d += brk;
	for (struct vma *v = (struct vma *)p->vmas; v; v = v->next) {
		uint64_t len = v->end - v->start;
		if (v->hb && v->hb->hold.len) {
			discarded += len;
			reserved += len;
			continue;
		}
		switch (v->kind) {
		case NX2_VMA_IMAGE:
			if (!v->se) {
				im += len;
				n++;
			}
			break;
		case RESV: reserved += len; break;
		case LOW:
			if (v->prot) {
				uint64_t c = nx2p_low_committed_in(v->start, len);
				d += c;
				anon += c;
				if (len > c)
					reserved += len - c;
			} else {
				reserved += len;
			}
			break;
		case WDATA: wfree += len - v->nlive * PAGE;   /* fall through */
		case WDATA_JIT: wdata += len; nw++; d += len; break;
		case NX2_VMA_STACK: stack += len; d += len; break;
		case NX2_VMA_SHARED: shared += len; d += len; break;
		case NX2_VMA_FILE:
			if (v->hb && v->hb->ro)
				rof += len;   /* counted once, in nx2_mm_report_shared */
			else
				file += len, d += len;
			break;
		default:
			anon += len;
			d += len;
			for (int k = 0; k < 8; k++)   /* most frequent sizes */
				if (!topc[k] || tops[k] == len) {
					tops[k] = len;
					topc[k]++;
					break;
				}
			hist[len < (1ULL << 20) ? 0 : len < (4ULL << 20) ? 1 : len < (8ULL << 20) ? 2 : len <= (9ULL << 20) ? 3 : 4]++;
			hsum[len < (1ULL << 20) ? 0 : len < (4ULL << 20) ? 1 : len < (8ULL << 20) ? 2 : len <= (9ULL << 20) ? 3 : 4] += len;
			break;
		}
	}
	nx2_mutex_unlock(plock(p));
	if (discarded)
		NX2_LOGI(MEM, 3075, "pid %d: %llu MiB discarded, addresses retained", p->pid,
			 (unsigned long long)(discarded >> 20));
	if (d >= (40ULL << 20))
		NX2_LOGI(MEM, 3062, "pid %d %s data: image-window %llu MiB (%d pieces, %llu MiB unused), stack %llu, shared %llu, "
			 "file %llu (+%llu in common), anonymous %llu MiB, brk %llu MiB, reserved virtual %llu MiB", p->pid, p->exe,
			 (unsigned long long)(wdata >> 20), nw, (unsigned long long)(wfree >> 20),
			 (unsigned long long)(stack >> 20), (unsigned long long)(shared >> 20), (unsigned long long)(file >> 20),
			 (unsigned long long)(rof >> 20), (unsigned long long)(anon >> 20), (unsigned long long)(brk >> 20), (unsigned long long)(reserved >> 20));
	if (d >= (40ULL << 20))
		NX2_LOGI(MEM, 3063, "pid %d anonymous areas: <1 MiB %d (%llu MiB), 1-4 MiB %d (%llu), 4-8 MiB %d (%llu), "
			 "8-9 MiB %d (%llu), larger %d (%llu MiB)", p->pid, hist[0], (unsigned long long)(hsum[0] >> 20),
			 hist[1], (unsigned long long)(hsum[1] >> 20), hist[2], (unsigned long long)(hsum[2] >> 20), hist[3],
			 (unsigned long long)(hsum[3] >> 20), hist[4], (unsigned long long)(hsum[4] >> 20));
	if (d >= (40ULL << 20)) {
		int b = 0;
		for (int k = 1; k < 8; k++)
			if (topc[k] > topc[b])
				b = k;
		NX2_LOGI(MEM, 3064, "pid %d most frequent anonymous size: %llu bytes x %d", p->pid, (unsigned long long)tops[b],
			 topc[b]);
	}
	*images = im;
	*data = d;
	*nimages = n;
	return 0;
}

void nx2_mm_usage(struct nx2_proc *p, uint64_t *images, uint64_t *data, int *nimages)
{
	mm_usage_gather(p, images, data, nimages, 0);
}

int nx2_mm_usage_try(struct nx2_proc *p, uint64_t *images, uint64_t *data, int *nimages)
{
	return mm_usage_gather(p, images, data, nimages, 1);
}

/* What the shared objects are: those of one directory, or of one name but for its numbers, together. Which of them take
 * the most was not to be seen: 98 MiB for the 23 KiB of Android's properties (run 0077). */
struct sh_group {
	char name[64];
	uint64_t bytes;
	unsigned objects, references;
};

static void sh_group_add(struct sh_group *g, int n, const struct shobj *o)
{
	char name[sizeof(g->name)];
	size_t k = 0;
	const char *p = o->path ? o->path : o->sysv ? "(shmget)" : "(no name)", *slash = strrchr(p, '/');
	const size_t dir = slash && strstr(p, "__properties__") ? (size_t)(slash - p) : strlen(p);
	for (size_t i = 0; i < dir && k < sizeof(name) - 1; i++)
		if (p[i] < '0' || p[i] > '9')
			name[k++] = p[i];
	name[k] = 0;
	int at = 0;
	while (at < n - 1 && g[at].objects && strcmp(g[at].name, name))
		at++;
	if (!g[at].objects)
		memcpy(g[at].name, at < n - 1 ? name : "(others)", at < n - 1 ? k + 1 : 9);
	g[at].bytes += o->cap;
	g[at].objects++;
	g[at].references += (unsigned)o->refs;
}

void nx2_mm_report_shared(void)
{
	static struct sh_group groups[400];
	enum { GROUPS = sizeof(groups) / sizeof(groups[0]), SAID = 14 };
	uint64_t backed = 0;
	unsigned objects = 0, references = 0;
	nx2_mutex_lock(&sh_lock);
	memset(groups, 0, sizeof(groups));
	for (const struct shobj *o = shobjs; o; o = o->next) {
		sh_group_add(groups, GROUPS, o);
		backed += o->cap;
		objects++;
		references += o->refs;
	}
	struct shobj *gone = sh_expired(nx2h_monotonic_ns());
	struct sh_group most[SAID];
	for (int i = 0; i < SAID; i++) {
		int m = 0;
		for (int k = 1; k < GROUPS; k++)
			if (groups[k].bytes > groups[m].bytes)
				m = k;
		most[i] = groups[m];
		groups[m].bytes = 0;
	}
	nx2_mutex_unlock(&sh_lock);
	sh_free_all(gone);
	NX2_LOGI(MEM, 3065, "shared objects: %u objects, %u references, %llu bytes backed (each object counted once)",
		 objects, references, (unsigned long long)backed);
	for (int i = 0; i < SAID && most[i].bytes >> 20; i++)
		NX2_LOGI(MEM, 3077, "shared: %4llu MiB in %u objects, %u references: %s", (unsigned long long)(most[i].bytes >> 20),
			 most[i].objects, most[i].references, most[i].name);
	backed = objects = references = 0;
	if (!nx2_mutex_trylock(&ro_lock))
		return;
	for (const struct rofile *r = rofiles; r; r = r->next) {
		backed += r->len;
		objects++;
		references += r->refs;
	}
	nx2_mutex_unlock(&ro_lock);
	NX2_LOGI(MEM, 3067, "read-only files in common: %u files, %u references, %llu MiB (each counted once)",
		 objects, references, (unsigned long long)(backed >> 20));
	backed = objects = references = 0;
	if (!nx2_mutex_trylock(&se_lock))
		return;
	for (const struct shared_elf *se = shared_elfs; se; se = se->next) {
		if (se->img)
			backed += se->img->map_len;
		objects++;
		references += (unsigned)se->refs;
	}
	nx2_mutex_unlock(&se_lock);
	NX2_LOGI(MEM, 3068, "shared ELF images in common: %u images, %u vma-refs, %llu MiB (each counted once)",
		 objects, references, (unsigned long long)(backed >> 20));
	struct nx2p_low_info li;
	nx2p_low_info(&li);
	NX2_LOGI(MEM, 3069, "low-4GiB window: reserved=%llu MiB, committed=%llu MiB, largest_free=%llu MiB, room for %u heaps",
		 (unsigned long long)(li.reserved >> 20), (unsigned long long)(li.committed >> 20),
		 (unsigned long long)(li.largest >> 20), li.heaps);
}

int nx2_mm_describe_pc(struct nx2_proc *p, uint64_t pc, char *out, size_t n, uint64_t *off)
{
	if (!out || !n)
		return 0;
	out[0] = 0;
	if (off)
		*off = 0;
	if (!p || !p->lock) {
		snprintf(out, n, "<no-proc>");
		return 0;
	}
	struct nx2_proc *own = nx2_mm_owner(p);
	nx2_mutex_lock(plock(own));
	int found = 0;
	for (struct vma *v = (struct vma *)own->vmas; v; v = v->next) {
		if (pc >= v->start && pc < v->end) {
			if (v->kind == NX2_VMA_IMAGE && v->img) {
				snprintf(out, n, "%s", v->img->path[0] ? v->img->path : "<image>");
				if (off)
					*off = pc - v->img->bias;
			} else if (v->kind == NX2_VMA_STACK) {
				snprintf(out, n, "[stack]");
				if (off)
					*off = pc - v->start;
			} else if (v->kind == WDATA_JIT) {
				snprintf(out, n, "[jit]");
				if (off)
					*off = pc - v->start;
			} else if (v->kind == WDATA) {
				snprintf(out, n, "[wdata]");
				if (off)
					*off = pc - v->start;
			} else if (v->kind == NX2_VMA_SHARED) {
				snprintf(out, n, "[shared]");
				if (off)
					*off = pc - v->start;
			} else if (v->kind == LOW) {
				snprintf(out, n, "[low]");
				if (off)
					*off = pc - v->start;
			} else {
				snprintf(out, n, "[anon]");
				if (off)
					*off = pc - v->start;
			}
			found = 1;
			break;
		}
	}
	nx2_mutex_unlock(plock(own));
	if (!found)
		snprintf(out, n, "<unmapped>");
	return found;
}
