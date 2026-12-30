/* SPDX-License-Identifier: GPL-2.0-or-later
 * Segmented block device for LKL: one disk = files <name>.000, <name>.001, ...
 * of SEG bytes each (FAT32 holds at most 4 GiB - 1 per file; 1 GiB keeps
 * copies and backups manageable). LKL sees a virtio-blk disk (vblk.c), whose
 * thread brings the requests here.
 *
 * Integrity: ext4 (with its journal) orders its writes with flush requests;
 * a flush fsyncs every segment written since the last flush, so what ext4
 * considers durable is on the card. Writes are pwrite-style (lseek+write,
 * one queue per disk) because Horizon's newlib has no preadv/pwritev.
 *
 * The disk can get another segment while it is in use (nx2_blk_extend); when
 * it does is grow.c's business.
 *
 * Two locks. "queue": one request at a time, with the files and everything
 * else that belongs to a request; held while the card works. "cache": the
 * lines, their order and the counters; never held while the card works, so
 * what is in the cache is there at once, whoever waits for the card. Whoever
 * needs both takes them in this order.
 */
#ifdef NX2_SIM
#include <sys/mman.h>
#endif
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <lkl.h>
#include <lkl_host.h>

#include "nx2diag.h"
#include "nx2prof.h"
#include "nx2host.h"
#include "../rt/sync/sync.h"
#include "nx2blk.h"
#include "pack.h"
#ifdef NX2_SIM
#include "nx2sim.h"
#endif

#define MAXSEG 256
/* Segments open at the same time. Nobody says how many files Horizon keeps
 * open on the card, and a disk whose last segments do not open would not
 * start any more. Up to 32 GiB nothing is ever closed. */
#define OPEN_SEGS 32

#define CHUNK (256U << 10)
#define BUCKETS 4096
#define SUPER 4096U          /* the first block, with the superblock in it */
struct line {
	uint64_t tag;
	unsigned start, end;   /* valid interval within this chunk */
	int busy;              /* being filled, without the lock: it stays where it is, and nobody reads it */
	char *data;
	struct line *prev, *next, *hash;
};
struct seg { int fd; int dirty; uint64_t used; };   /* fd -1: not open now */
struct nx2_blk {
	struct nx2_mutex stat_lock;   /* never held during a transfer */
	struct nx2_blk_stats stat;
	char base[256];
	uint64_t seg_size, capacity;
	int nseg, readonly;
	int open_now, open_max;
	uint64_t fs_bytes;      /* the ext4 on it, as its superblock said at the start (0: none) */
	uint64_t super_bytes;   /* and as it says on the card now */
	char *super;            /* a larger superblock that waits for the next flush (hold_super) */
	int held;
	uint64_t turn;          /* counts the uses of segments, for seg.used */
	struct seg seg[MAXSEG];
	uint64_t reads, writes, flushes, rbytes, wbytes, errors;
	struct nx2_mutex queue, cache;   /* see above */
	struct line *lines, *buckets[BUCKETS], *head, *tail;
	char *data;
	char *boot_data;
	uint64_t boot_bytes;
	char *bounce;           /* what goes to the card (write_gathered) */
	uint64_t cache_size, hits, misses, card_reads, card_bytes, card_ns, card_requests, next_read;
	uint64_t own_reads, own_bytes;   /* of these, what requests read themselves, and nobody ahead of them */
	struct ahead *ahead;    /* reading what the start is known to need (ahead_start) */
	struct kept *kept;      /* after the start: what every program reads (nx2_blk_settle) */
	uint64_t keeps;         /* so much memory it had the first time */
#ifdef NX2_SIM
	uint32_t *record;       /* NX2SIM_BLK_RECORD: the chunks in the order of their first use */
	uint32_t *record_ms;    /* and when that was, since the disk was opened */
	uint64_t opened;
	unsigned nrecord;
	uint8_t *recorded;
	uint64_t mbps, lat_us, read_us, service_ns, delay_ns;
	int extended;           /* got a segment since the start */
#endif
};

static void ahead_start(struct nx2_blk *b, const unsigned char *super);

static void cache_init(struct nx2_blk *b, unsigned long most, int boot)
{
	const char *v = getenv("NX2_BLK_CACHE_MB");
	uint64_t avail = nx2h_info()->mem_avail_at_start;
	/* Bound the SD cache:
	 *   Keep at least 256 MiB more heap headroom for concurrent exec and fork on MKW.
	 *   >=8 GiB free (MKW on the console): 640 MiB. KDE, its programs and
	 *                Firefox read about 1.5 GiB, a third of it twice with
	 *                256 MiB; the lowest free memory seen with all of them
	 *                open was 1.7 GiB (session 48).
	 *   >=3 GiB free (4 GiB sim):    256 MiB SD block cache
	 *   >=1 GiB free (Civ VII):       48 MiB SD block cache
	 *   < 1 GiB free:                 16 MiB SD block cache */
	unsigned long mb = avail >= (8192ULL << 20) ? 640
			 : avail >= (3072ULL << 20) ? 256
			 : avail >= (1024ULL << 20) ? 48
			 : 16;
	if (most && mb > most)
		mb = most;
	if (v) {
		char *end;
		mb = strtoul(v, &end, 10);
		if (*v < '0' || *v > '9' || *end || mb > 1024) {
			NX2_LOGW(BLK, 11012, "invalid NX2_BLK_CACHE_MB, cache disabled");
			return;
		}
	}
	uint64_t size = mb << 20;
	if (size > b->capacity)
		size = (b->capacity + CHUNK - 1) & ~(uint64_t)(CHUNK - 1);
	if (!size || size > avail / 4)
		return;
	unsigned count = size / CHUNK;
	b->lines = calloc(count, sizeof(*b->lines));
	if (!b->lines)
		return;
	/* Keep the fast read-ahead window until the first game. Allocate its
	 * temporary part in one piece so it can also hold a large game library. */
	uint64_t keep = boot && count >= 4 ? (count / 4) * CHUNK : size;
	b->data = nx2h_stage_alloc(keep);
	if (!b->data) {
		free(b->lines);
		b->lines = NULL;
		return;
	}
	if (size > keep && (b->boot_data = nx2h_stage_alloc(size - keep)))
		b->boot_bytes = size - keep;
	b->cache_size = keep + b->boot_bytes;
	count = b->cache_size / CHUNK;
	for (unsigned i = 0; i < count; i++) {
		uint64_t off = (uint64_t)i * CHUNK;
		b->lines[i].data = off < keep ? b->data + off : b->boot_data + (off - keep);
	}
	b->head = b->lines;
	b->tail = b->lines + count - 1;
	for (unsigned i = 1; i < count; i++) {
		b->lines[i - 1].next = b->lines + i;
		b->lines[i].prev = b->lines + i - 1;
	}
}

static struct line *lookup(struct nx2_blk *b, uint64_t tag)
{
	for (struct line *l = b->buckets[tag % BUCKETS]; l; l = l->hash)
		if (l->tag == tag)
			return l;
	return NULL;
}

static void touch(struct nx2_blk *b, struct line *l)
{
	if (l == b->head)
		return;
	l->prev->next = l->next;
	if (l->next)
		l->next->prev = l->prev;
	else
		b->tail = l->prev;
	l->prev = NULL;
	l->next = b->head;
	b->head->prev = l;
	b->head = l;
}

static int waits(const struct nx2_blk *b, uint64_t tag);

/* ---- what every program reads when it starts ----
 * 207 MiB of libraries, tables and the classes of the phone, the same for each. A large app often drives them out of
 * the kernel's cache, and then the next one waits for the card: that was so for 11 of 19 apps in run 0049, for three to
 * five seconds each. Packed they are 95 MiB, and that is what the start had for reading ahead: from then on they stay
 * there, and a piece costs 0.2 ms instead of 6. The file is made with the disk (tools/disk/first_start.sh). */
struct kept {
	struct nx2_blk *b;
	struct nx2_pack *pack;
	uint16_t *piece;         /* of each chunk, + 1; 0: not among them */
	unsigned chunks, pieces;
	unsigned char *memory;
	uint64_t size, used;
	nx2h_thread_t thread;
	int runs, users;         /* users: whoever unpacks from it just now */
	_Atomic int ready, stop;
};

static void kept_free(struct kept *k)
{
	if (!k)
		return;
	nx2_pack_close(k->pack);
	free(k->piece);
	free(k);
}

/* The chunk into l, which is busy; the cache's lock is given back meanwhile. 0: it is there */
static int kept_get(struct nx2_blk *b, uint64_t tag, struct line *l)
{
	struct kept *k = b->kept;
	if (!k || !k->ready || !k->piece[tag])
		return -1;
	l->start = l->end = 0;
	l->busy = 1;
	k->users++;
	nx2_mutex_unlock(&b->cache);
	const int bad = nx2_pack_piece(k->pack, k->piece[tag] - 1U, (unsigned char *)l->data);
	nx2_mutex_lock(&b->cache);
	k->users--;
	l->busy = 0;
	if (bad)
		return -1;
	l->end = CHUNK;
	k->used++;
	return 0;
}

static void kept_main(void *arg)
{
	struct kept *k = arg;
	uint64_t reads, bytes, ns;
	k->pieces = nx2_pack_hold(k->pack, k->memory, k->size, &k->stop);
	for (unsigned i = 0; i < k->pieces; i++)
		if (nx2_pack_number(k->pack, i) < k->chunks)
			k->piece[nx2_pack_number(k->pack, i)] = (uint16_t)(i + 1);
	nx2_pack_costs(k->pack, &reads, &bytes, &ns);
	nx2_mutex_lock(&k->b->cache);
	k->b->card_reads += reads;
	k->b->card_bytes += bytes;
	k->b->card_ns += ns;
	k->ready = k->pieces != 0;
	nx2_mutex_unlock(&k->b->cache);
	if (k->pieces)
		NX2_LOGI(BLK, 11065, "what every program reads stays in memory: %u of %u pieces, %llu MiB as %llu, from the card in %.1f s",
			 k->pieces, nx2_pack_pieces(k->pack), (unsigned long long)k->pieces * CHUNK >> 20, (unsigned long long)(bytes >> 20),
			 (double)ns / 1e9);
	else if (!k->stop)
		NX2_LOGW(BLK, 11065, "what every program reads is damaged on the card, and is read as it is needed");
}

/* The oldest goes. What was fetched ahead and not asked for yet stays: among
 * all that is old it is what is asked for next. */
static struct line *replace(struct nx2_blk *b, uint64_t tag)
{
	struct line *l = b->tail;
	while (l && (l->busy || waits(b, l->tag)))
		l = l->prev;
	for (l = l ? l : b->tail; l->busy; l = l->prev)   /* two at most, of sixteen or more */
		;
	struct line **pp = &b->buckets[l->tag % BUCKETS];
	while (*pp && *pp != l)
		pp = &(*pp)->hash;
	if (*pp)
		*pp = l->hash;
	l->tag = tag;
	l->start = l->end = 0;
	l->hash = b->buckets[tag % BUCKETS];
	b->buckets[tag % BUCKETS] = l;
	return l;
}

static int seg_path(const struct nx2_blk *b, int i, char *out, size_t n)
{
	return snprintf(out, n, "%s.%03d", b->base, i);
}

/* Closes the segment that was not used for the longest time, its data on the
 * card first. One that cannot write it out stays open and marked. */
static int close_oldest(struct nx2_blk *b)
{
	int old = -1;
	for (int i = 0; i < b->nseg; i++)
		if (b->seg[i].fd >= 0 && (old < 0 || b->seg[i].used < b->seg[old].used))
			old = i;
	if (old < 0)
		return -1;
	struct seg *s = &b->seg[old];
	if (s->dirty && fsync(s->fd)) {
		b->errors++;
		NX2_LOGE(BLK, 11011, "%s segment %d: fsync failed (errno %d)", b->base, old, errno);
		return -1;
	}
	close(s->fd);
	s->fd = -1;
	s->dirty = 0;
	b->open_now--;
	return 0;
}

static int seg_fd(struct nx2_blk *b, int i)
{
	struct seg *s = &b->seg[i];
	s->used = ++b->turn;
	while (s->fd < 0) {
		if (b->open_now >= b->open_max && close_oldest(b))
			return -1;
		char p[300];
		seg_path(b, i, p, sizeof(p));
		s->fd = open(p, b->readonly ? O_RDONLY : O_RDWR);
		if (s->fd >= 0) {
			b->open_now++;
		} else if (errno == ENOENT || b->open_now < 2) {
			return -1;
		} else {   /* the system keeps fewer open than we do */
			NX2_LOGW(BLK, 11005, "segment %s: open failed (%d) with %d open, going on with fewer", p, errno,
				 b->open_now);
			b->open_max = b->open_now;
		}
	}
	return s->fd;
}

static uint32_t le32(const unsigned char *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

uint64_t nx2_ext4_bytes(const unsigned char *sb)
{
	uint32_t log = le32(sb + 0x18);
	if (sb[0x38] != 0x53 || sb[0x39] != 0xef || log > 6)
		return 0;
	uint64_t blocks = le32(sb + 4);
	if (le32(sb + 0x60) & 0x80)   /* 64bit */
		blocks |= (uint64_t)le32(sb + 0x150) << 32;
	return blocks << (10 + log);
}

static char problem[160];
const char *nx2_blk_problem(void) { return problem; }

struct nx2_blk *nx2_blk_open(const char *base, int flags)
{
	struct nx2_blk *b = calloc(1, sizeof(*b));
	problem[0] = 0;
	if (!b)
		return NULL;
	b->open_max = OPEN_SEGS;
	const char *most = getenv("NX2_BLK_OPEN");   /* tests */
	if (most && atoi(most) > 0)
		b->open_max = atoi(most);
#ifdef NX2_SIM
	if (nx2sim_parameter("NX2SIM_SD_BW_MBPS", 1000000, &b->mbps) ||
	    nx2sim_parameter("NX2SIM_SD_LAT_US", 10000000, &b->lat_us) ||
	    nx2sim_parameter("NX2SIM_SD_READ_US", 1000000, &b->read_us)) {   /* for each read of the card, not for each request */
		free(b);
		return NULL;
	}
#endif
	nx2_mutex_init(&b->queue, 0);
	nx2_mutex_init(&b->cache, 0);
	nx2_mutex_init(&b->stat_lock, 0);
	snprintf(b->base, sizeof(b->base), "%s", base);
	b->readonly = (flags & NX2_BLK_READONLY) != 0;
	const char *name = strrchr(base, '/');   /* for the user: "root" */
	name = name ? name + 1 : base;
	int whole = 1;
	for (int i = 0; i < MAXSEG; i++) {
		char p[300];
		seg_path(b, i, p, sizeof(p));
		struct stat sb;
		if (stat(p, &sb) != 0)
			break;
		uint64_t size = (uint64_t)sb.st_size;
		if (i == 0)
			b->seg_size = size;
		/* only the last one may be shorter: the place of all others follows from it */
		if (size > b->seg_size || b->capacity != (uint64_t)i * b->seg_size) {
			int bad = size > b->seg_size ? i : i - 1;
			NX2_LOGE(BLK, 11001, "segment %s has %llu bytes, expected %llu", p, (unsigned long long)size,
				 (unsigned long long)b->seg_size);
			snprintf(problem, sizeof(problem), "%.40s.%03d or a file before it has the wrong size", name, bad);
			whole = 0;
			break;
		}
		b->seg[i].fd = -1;
		b->nseg = i + 1;
		if (i < b->open_max && seg_fd(b, i) < 0) {
			NX2_LOGE(BLK, 11002, "segment %s: open failed (%d)", p, errno);
			snprintf(problem, sizeof(problem), "%.40s.%03d cannot be opened", name, i);
			whole = 0;
			break;
		}
		b->capacity += size;
	}
	if (whole && (!b->nseg || !b->seg_size || b->seg_size % 4096)) {
		NX2_LOGE(BLK, 11003, "disk %s: no usable segments", base);
		snprintf(problem, sizeof(problem), "%.40s.000 is missing or damaged", name);
		whole = 0;
	}
	/* ext4 refuses a disk that is smaller than its file system, but does not
	 * say why: a segment was not copied, or the card was full. */
	unsigned char sb[1024];
	int first = whole ? seg_fd(b, 0) : -1;
	if (first >= 0 && lseek(first, 1024, SEEK_SET) == 1024 && read(first, sb, sizeof(sb)) == (ssize_t)sizeof(sb))
		b->fs_bytes = b->super_bytes = nx2_ext4_bytes(sb);
	if (whole && b->fs_bytes > b->capacity) {
		int last = (int)((b->fs_bytes - 1) / b->seg_size);
		NX2_LOGE(BLK, 11006, "disk %s: the file system needs %llu MiB, its %d segments have %llu MiB", base,
			 (unsigned long long)(b->fs_bytes >> 20), b->nseg, (unsigned long long)(b->capacity >> 20));
		snprintf(problem, sizeof(problem), "%.40s.000 to %.40s.%03d are needed, %s", name, name, last,
			 b->nseg > last ? "the last one is too short" : "not all of them are there");
		whole = 0;
	}
	if (!whole) {
		for (int i = 0; i < b->nseg; i++)
			if (b->seg[i].fd >= 0)
				close(b->seg[i].fd);
		free(b);
		return NULL;
	}
	if (!b->readonly) {   /* from a start that ended while the disk grew */
		char p[300];
		snprintf(p, sizeof(p), "%s.grow", base);
		if (!unlink(p))
			NX2_LOGI(BLK, 11007, "unfinished segment %s removed", p);
		/* a last segment that is too short, and that ext4 does not use:
		 * whole again, or no other could follow it */
		uint64_t full = (uint64_t)b->nseg * b->seg_size;
		int fd = b->fs_bytes && b->capacity < full && b->fs_bytes <= full - b->seg_size ? seg_fd(b, b->nseg - 1) : -1;
		if (fd >= 0 && !ftruncate(fd, (off_t)b->seg_size)) {
			NX2_LOGI(BLK, 11007, "segment %d had only %llu MiB, completed", b->nseg - 1,
				 (unsigned long long)((b->capacity + b->seg_size - full) >> 20));
			b->capacity = full;
		}
	}
	NX2_LOGI(BLK, 11000, "disk %s: %d segments of %llu MiB, %llu MiB in all%s", base, b->nseg,
		 (unsigned long long)(b->seg_size >> 20), (unsigned long long)(b->capacity >> 20),
		 b->readonly ? ", read-only" : "");
	cache_init(b, (unsigned long)(flags >> 8), flags & NX2_BLK_BOOT_CACHE);
#ifdef NX2_SIM
	const size_t l = strlen(b->base);
	if (getenv("NX2SIM_BLK_RECORD") && l >= 5 && !strcmp(b->base + l - 5, "/root")) {
		b->record = calloc(b->capacity / CHUNK + 1, sizeof(*b->record));
		b->recorded = calloc(b->capacity / CHUNK + 1, 1);
		b->record_ms = calloc(b->capacity / CHUNK + 1, sizeof(*b->record_ms));
		b->opened = nx2h_monotonic_ns();
		if (!b->recorded || !b->record_ms)
			b->record = NULL;
	}
#endif
	if (b->readonly && b->fs_bytes)
		ahead_start(b, sb);
	return b;
}

static int get_capacity(struct lkl_disk disk, unsigned long long *res)
{
	*res = ((struct nx2_blk *)disk.handle)->capacity;
	return 0;
}

#ifdef NX2_SIM
/* NX2SIM_LOCK_IO=1: as on the console, whole pages of a buffer cannot be
 * written while the file system service reads it (a little longer here, so
 * that somebody has the time to try). NX2SIM_DIRECT_WRITE=1: writes without
 * write_gathered, as they were up to session 61. */
static void lock_pages(const char *buf, uint64_t len, int on)
{
	static int want = -1;
	if (want < 0)
		want = getenv("NX2SIM_LOCK_IO") != NULL;
	uintptr_t lo = ((uintptr_t)buf + 4095) & ~4095UL, hi = ((uintptr_t)buf + len) & ~4095UL;
	if (!want || hi <= lo)
		return;
	if (!on)
		usleep(300);
	mprotect((void *)lo, hi - lo, on ? PROT_READ : PROT_READ | PROT_WRITE);
}
#else
#define lock_pages(buf, len, on) ((void)0)
#endif

#ifdef NX2_SIM
#include "blk_crash.h"
#else
#define crash_before(...) ((void)0)
#define crash_flushed() ((void)0)
#endif

/* The start always needs the same parts of the disk in nearly the same order.
 * They are beside it in one packed file (pack.h), and a thread of its own
 * fills the cache from there before anybody asks. It leaves out what was asked
 * for already.
 *
 * How far ahead: the file has an order, and `front` is the last place in it up
 * to which this start has come. The thread stays a window beyond that. Not
 * every start needs everything, and some things a little later: what lies a
 * good way behind the front and was not asked for gives its place. When all of
 * it was kept until somebody asked, it filled the window, and four of ten
 * pieces were asked for before their turn came.
 *
 * Without the file, or when something is wrong with it, the start reads as it
 * comes. Only for a disk that nobody writes to. */
struct ahead {
	nx2h_thread_t thread;
	struct nx2_blk *b;
	struct nx2_pack *pack;
	uint8_t *state;            /* of each chunk: ASKED, FETCHED (both under the cache's lock) */
	uint32_t *place;           /* of each chunk in the pack, NOWHERE: not in it */
	unsigned chunks, window, late_by;    /* how far ahead, and how far behind it still counts */
	unsigned front, next;      /* see above; the next one to be fetched (both likewise) */
	_Atomic int stop;
};
enum { ASKED = 1, FETCHED = 2 };
#define NOWHERE UINT32_MAX
_Static_assert(CHUNK == NX2_PACK_PIECE, "the pack has the pieces of the cache");

static int waits(const struct nx2_blk *b, uint64_t tag)
{
	const struct ahead *a = b->ahead;
	return a && !a->stop && tag < a->chunks && a->state[tag] == FETCHED && a->place[tag] + a->late_by >= a->front;
}

static void note_use(struct nx2_blk *b, uint64_t tag)
{
	struct ahead *a = b->ahead;
	if (a && tag < a->chunks && !(a->state[tag] & ASKED)) {
		a->state[tag] |= ASKED;
		/* one that comes far too early says nothing about the others */
		const uint32_t at = a->place[tag], reach = (a->front > a->next ? a->front : a->next) + a->window;
		if (at != NOWHERE && at > a->front && at <= reach)
			a->front = at;
	}
#ifdef NX2_SIM
	if (b->record && tag < b->capacity / CHUNK && !b->recorded[tag]) {
		b->recorded[tag] = 1;
		b->record_ms[b->nrecord] = (uint32_t)((nx2h_monotonic_ns() - b->opened) / 1000000);
		b->record[b->nrecord++] = (uint32_t)tag;
	}
#endif
}

/* Until the thread is no longer too far ahead */
static void ahead_room(struct ahead *a)
{
	struct nx2_blk *b = a->b;
	uint64_t since = nx2h_monotonic_ns();
	for (unsigned before = 0; !a->stop; nx2h_sleep_ns(1000000)) {
		nx2_mutex_lock(&b->cache);
		const uint64_t now = nx2h_monotonic_ns();
		if (a->front != before) {
			before = a->front;
			since = now;
		} else if (a->next >= a->front + a->window && now - since > 3000000000ULL) {
			a->front += a->window / 4;     /* another kind of start: it asks for something else altogether */
		}
		const int room = a->next < a->front + a->window;
		nx2_mutex_unlock(&b->cache);
		if (room)
			return;
	}
}

/* All of it is there. What nobody has asked for five seconds after the last one was asked for is not needed this
 * time, and gives its place like everything else that is old. */
static void ahead_rest(struct ahead *a)
{
	unsigned before = ~0U;
	for (int quiet = 0; quiet < 50 && !a->stop; quiet++) {
		nx2h_sleep_ns(100000000);
		nx2_mutex_lock(&a->b->cache);
		if (a->front != before)
			quiet = 0;
		before = a->front;
		nx2_mutex_unlock(&a->b->cache);
	}
	a->stop = 1;
}

static void ahead_main(void *arg)
{
	struct ahead *a = arg;
	struct nx2_blk *b = a->b;
	const uint64_t t0 = nx2h_monotonic_ns();
	const unsigned all = nx2_pack_pieces(a->pack);
	unsigned got = 0, late = 0;
	uint64_t reads = 0, bytes = 0, ns = 0;
	uint32_t tag;
	int r = 0;
	while (!a->stop) {
		/* Whoever waits for the card meanwhile gets it after a megabyte, 12 ms. To let him go first would
		 * only take longer: in the time of his 256 KiB this here fetches a whole megabyte, unpacked. */
		ahead_room(a);
		r = nx2_pack_next(a->pack, &tag);
#ifdef NX2_SIM
		uint64_t before = reads;   /* a card as slow as the console's */
		nx2_pack_costs(a->pack, &reads, &bytes, &ns);
		if (reads != before && (b->mbps || b->lat_us || b->read_us))
			nx2h_sleep_ns((b->lat_us + b->read_us) * 1000 + (b->mbps ? (1ULL << 20) * 1000 / b->mbps : 0));
#endif
		if (r <= 0)
			break;
		if (tag >= a->chunks) {
			r = -1;
			break;
		}
		nx2_mutex_lock(&b->cache);
		a->next++;
		if (a->stop || a->state[tag] & ASKED || lookup(b, tag)) {
			nx2_mutex_unlock(&b->cache);
			late++;
			continue;
		}
		struct line *l = replace(b, tag);
		l->busy = 1;
		nx2_mutex_unlock(&b->cache);
		const int bad = nx2_pack_unpack(a->pack, (unsigned char *)l->data);
		nx2_mutex_lock(&b->cache);
		l->busy = 0;
		if (!bad) {
			l->end = CHUNK;
			touch(b, l);
			a->state[tag] |= FETCHED;
			got++;
		}
		nx2_mutex_unlock(&b->cache);
		if (bad) {
			r = -1;
			break;
		}
	}
	nx2_pack_costs(a->pack, &reads, &bytes, &ns);
	nx2_pack_close(a->pack);
	a->pack = NULL;
	nx2_mutex_lock(&b->cache);
	b->card_reads += reads;
	b->card_bytes += bytes;
	b->card_ns += ns;
	unsigned never = 0;
	for (unsigned i = 0; i < a->chunks; i++)
		never += a->state[i] == FETCHED;
	nx2_mutex_unlock(&b->cache);
	if (r < 0)
		NX2_LOGW(BLK, 11062, "the start pack is damaged, the rest of the start reads as it comes");
	NX2_LOGI(BLK, 11061, "read ahead for the start: %u of %u chunks, %u were asked for before, %u not yet, %llu MiB of the card in %.1f s, over %.1f s%s",
		 got, all, late, never, (unsigned long long)(bytes >> 20), (double)ns / 1e9, (double)(nx2h_monotonic_ns() - t0) / 1e9,
		 a->stop ? ", stopped" : "");
	ahead_rest(a);
}

static void ahead_start(struct nx2_blk *b, const unsigned char *super)
{
	char path[300];
	const char *why;
	const size_t l = strlen(b->base);
	if (!b->data || b->cache_size < 16 * CHUNK || l < 5 || strcmp(b->base + l - 5, "/root"))
		return;
	snprintf(path, sizeof(path), "%.*sstart.pak", (int)(l - 4), b->base);
	struct nx2_pack *pack = nx2_pack_open(path, super, &why);
	if (!pack) {
		if (why)
			NX2_LOGW(BLK, 11062, "%s is not used, the start reads as it comes: %s", path, why);
		return;
	}
	struct ahead *a = calloc(1, sizeof(*a));
	if (a) {
		const unsigned lines = (unsigned)(b->cache_size / CHUNK);
		*a = (struct ahead){ .b = b, .pack = pack, .chunks = (unsigned)((b->capacity + CHUNK - 1) / CHUNK),
				     .window = lines * 5 / 8, .late_by = lines / 4 };
		a->state = calloc(a->chunks, 1);
		a->place = malloc(a->chunks * sizeof(*a->place));
		for (unsigned i = 0; a->place && i < a->chunks; i++)
			a->place[i] = NOWHERE;
		for (unsigned i = 0; a->place && i < nx2_pack_pieces(pack); i++)
			if (nx2_pack_number(pack, i) < a->chunks)
				a->place[nx2_pack_number(pack, i)] = i;
	}
	b->ahead = a && a->state && a->place ? a : NULL;
	if (!b->ahead || nx2h_thread_create(&a->thread, ahead_main, a, NULL, 128 * 1024, -1)) {
		NX2_LOGW(BLK, 11062, "no memory or thread to read ahead, the start reads as it comes");
		b->ahead = NULL;
		nx2_pack_close(pack);
		if (a) {
			free(a->state);
			free(a->place);
		}
		free(a);
	}
}

static void ahead_stop(struct nx2_blk *b)
{
	struct ahead *a = b->ahead;
	if (!a)
		return;
	a->stop = 1;
	nx2h_thread_join(a->thread);
	b->ahead = NULL;
	free(a->state);
	free(a->place);
	free(a);
}

#ifdef NX2_SIM
/* NX2SIM_BLK_TRACE: a file for every read from the card, "<ms> <disk> <offset> <bytes> <speculative>", and with an r
 * at its end for each that the kernel asks for. What reads so much when an app starts? tools/disk/reads.py tells
 * the files, and first_start.sh makes apps.pak of it. */
static void trace_read(const struct nx2_blk *b, uint64_t off, uint64_t len, const char *kind)
{
	static FILE *f;
	static int off_;
	if (!f && !off_) {
		const char *path = getenv("NX2SIM_BLK_TRACE");
		f = path ? fopen(path, "w") : NULL;
		off_ = !f;
		if (f)
			setvbuf(f, NULL, _IOLBF, 0);
	}
	const char *name = strrchr(b->base, '/');
	if (f)
		fprintf(f, "%llu %s %llu %llu %s\n", (unsigned long long)(nx2h_monotonic_ns() / 1000000), name ? name + 1 : b->base,
			(unsigned long long)off, (unsigned long long)len, kind);
}
#endif

/* Called with both locks, and gives the cache's back while the card works.
 * What it reads into belongs to the request or is marked as busy. */
static int transfer(struct nx2_blk *b, int wr, uint64_t off, char *buf, uint64_t len, int speculative)
{
	uint64_t bytes = 0, reads = 0, ns = 0;
	int failed = 0;
	nx2_mutex_unlock(&b->cache);
	while (len && !failed) {
		int i = (int)(off / b->seg_size);
		uint64_t so = off % b->seg_size, n = b->seg_size - so;
		if (n > len)
			n = len;
		if (i >= b->nseg) {
			failed = 1;
			break;
		}
		struct seg *s = &b->seg[i];
		/* newlib has no pread. Never cache a partial transfer. */
		int fd = seg_fd(b, i), ok = fd >= 0 && lseek(fd, (off_t)so, SEEK_SET) == (off_t)so;
		uint64_t done = 0;
		if (wr && ok)
			crash_before(b, fd, off, so, buf, n);
		if (wr)
			lock_pages(buf, n, 1);
		const uint64_t t0 = wr ? 0 : nx2h_monotonic_ns();
		while (ok && done < n) {
			ssize_t r = wr ? (ssize_t)write(fd, buf + done, n - done)
					  : (ssize_t)read(fd, buf + done, n - done);
			if (r <= 0) {
				if (r < 0 && errno == EINTR)
					continue;
				ok = 0;
				break;
			}
			done += (uint64_t)r;
		}
		if (wr)
			lock_pages(buf, n, 0);
		if (wr && done)
			s->dirty = 1; /* even after a short write followed by an error */
		if (!wr) {
			reads++;
			bytes += done;
			ns += nx2h_monotonic_ns() - t0;
#ifdef NX2_SIM
			trace_read(b, off, done, speculative ? "1" : "0");
#endif
		}
		if (!ok) {
			failed = 1;
			if (!speculative)   /* else just the requested bytes are tried again before it is an error */
				NX2_LOGE(BLK, 11010, "%s segment %d at %llu: %s failed (errno %d)", b->base, i,
					 (unsigned long long)so, wr ? "write" : "read", errno);
		}
		off += n;
		buf += n;
		len -= n;
	}
	nx2_mutex_lock(&b->cache);
	b->card_reads += reads;
	b->card_bytes += bytes;
	b->card_ns += ns;
	b->own_reads += reads;
	b->own_bytes += bytes;
	b->errors += failed && !speculative;
	return failed ? -1 : 0;
}

/* Coalesce iovecs, prefetch for larger requests and sequential reads.
 * Never extend across a segment or fail demand I/O on speculative bytes. */
static int cached_read(struct nx2_blk *b, uint64_t off, char *buf, uint64_t len, uint64_t left)
{
	while (len) {
		uint64_t tag = off / CHUNK;
		unsigned pos = off % CHUNK, room = CHUNK - pos;
		uint64_t seg_left = b->seg_size - off % b->seg_size;
		if (room > seg_left)
			room = seg_left;
		if (room > b->capacity - off)
			room = b->capacity - off;
		unsigned n = len < room ? len : room;
		note_use(b, tag);
		struct line *l;
		while ((l = lookup(b, tag)) && l->busy) {   /* it is being unpacked, a matter of 0.2 ms */
			nx2_mutex_unlock(&b->cache);
			nx2h_sleep_ns(50000);
			nx2_mutex_lock(&b->cache);
		}
		if (!l)
			l = replace(b, tag);
		touch(b, l);
		char *data = l->data;
		if ((pos >= l->start && pos < l->end) || !kept_get(b, tag, l)) {
			b->hits++;
			if (n > l->end - pos)
				n = l->end - pos;
		} else {
			b->misses++;
			unsigned demand = left < room ? left : room, fill = demand;
			/* On Switch 2 every SD read costs ~8 ms regardless of size up to 256 KiB:
			 * fill the whole chunk on sequential reads and 128 KiB on medium reads. */
			if (off && off == b->next_read && fill < CHUNK)
				fill = CHUNK;
			else if (left >= (16U << 10) && fill < (128U << 10))
				fill = 128U << 10;
			if (fill > room)
				fill = room;
			unsigned start = l->end == pos ? l->start : pos;
			l->start = l->end = 0;
			l->busy = 1;
			int rc = transfer(b, 0, off, data + pos, fill, fill > demand);
			if (rc && fill > demand) {
				fill = demand;
				rc = transfer(b, 0, off, data + pos, fill, 0);
			}
			l->busy = 0;
			if (rc)
				return -1;
			l->start = start;
			l->end = pos + fill;
		}
		memcpy(buf, data + pos, n);
		buf += n;
		off += n;
		len -= n;
		left -= n;
	}
	return 0;
}

/* The whole read from the cache, or nothing: called by the kernel itself,
 * which must not wait. The lock is never held longer than it takes to copy
 * half a megabyte, mostly much shorter. */
int nx2_blk_read_cached(struct nx2_blk *b, uint64_t sector, const struct iovec *v, int n)
{
	uint64_t off = sector * 512, len = 0;
	for (int i = 0; i < n; i++)
		len += v[i].iov_len;
	if (!b->data || !len || len > CHUNK || sector > b->capacity / 512 || len > b->capacity - off)
		return 0;
	int mine = nx2_mutex_trylock(&b->cache);
	for (int i = 0; !mine && i < 5000; i++)
		mine = !b->cache.state && nx2_mutex_trylock(&b->cache);
	if (!mine)
		return 0;
	int ok = !(b->held && off < SUPER);
	for (uint64_t a = off; ok && a < off + len;) {
		struct line *l = lookup(b, a / CHUNK);
		uint64_t start = a % CHUNK, end = off + len - (a - start);
		if (end > CHUNK)
			end = CHUNK;
		ok = l && !l->busy && start >= l->start && end <= l->end;
		a += end - start;
	}
	if (ok) {
#ifdef NX2_SIM
		trace_read(b, off, len, "r");
#endif
		for (int i = 0; i < n; i++) {
			char *to = v[i].iov_base;
			for (uint64_t left = v[i].iov_len; left;) {
				struct line *l = lookup(b, off / CHUNK);
				uint64_t pos = off % CHUNK, part = left < CHUNK - pos ? left : CHUNK - pos;
				touch(b, l);
				note_use(b, off / CHUNK);
				memcpy(to, l->data + pos, part);
				to += part;
				off += part;
				left -= part;
			}
		}
		b->hits += (uint64_t)n;
		b->reads++;
		b->rbytes += len;
		b->next_read = off;
	}
	nx2_mutex_unlock(&b->cache);
	return ok;
}

/* Writing goes through a buffer of our own, in pieces as large as it is.
 *
 * Horizon takes the right to write away from the pages of a buffer while the
 * file system service reads it, and the guest kernel goes on running while
 * the disk's thread writes (vblk.c): Linux lets a program change a page that
 * is being written back. On the console that is a fault, and the end of the
 * host program (sessions 56 and 61, both just after copying 36 MB).
 * It is also faster: a request came as up to 126 writes of 4 KiB. */
#define BOUNCE (512U << 10)
static int bounce_buffer(struct nx2_blk *b)
{
	if (!b->bounce && (b->bounce = nx2h_stage_alloc(BOUNCE + SUPER)))
		b->super = b->bounce + BOUNCE;
	return b->bounce ? 0 : -1;
}

/* When ext4 grows, it writes the superblock with the new size and then the
 * descriptions of the new block groups. The kernel checks both when it mounts
 * a disk, before it replays the journal: had the program ended between the
 * two, it would refuse the disk for good, and e2fsck as well. A disk may
 * write in any order what lies between two flushes, so the superblock that
 * makes the file system larger is kept here, and goes to the card when
 * everything else is safe there (flush_all). 1: it was kept. */
static int hold_super(struct nx2_blk *b, uint64_t off, const char *data, uint64_t len)
{
	if (off || len < SUPER || !b->super_bytes || nx2_ext4_bytes((const unsigned char *)data + 1024) <= b->super_bytes)
		return 0;
	memcpy(b->super, data, SUPER);
	b->held = 1;
	return 1;
}

static int write_out(struct nx2_blk *b, uint64_t off, const char *data, uint64_t len)
{
	if (hold_super(b, off, data, len)) {
		off += SUPER;
		data += SUPER;
		len -= SUPER;
	}
	return len ? transfer(b, 1, off, (char *)data, len, 0) : 0;
}

static int read_bounced(struct nx2_blk *b, uint64_t off, char *to, uint64_t len)   /* without a cache */
{
	if (bounce_buffer(b))
		return -1;
	for (uint64_t n; len; off += n, to += n, len -= n) {
		n = len < BOUNCE ? len : BOUNCE;
		if (transfer(b, 0, off, b->bounce, n, 0))
			return -1;
		memcpy(to, b->bounce, n);
	}
	return 0;
}

static int write_gathered(struct nx2_blk *b, uint64_t off, const struct iovec *v, int count)
{
	if (bounce_buffer(b))
		return -1;
	unsigned have = 0;
	for (int i = 0; i < count; i++) {
		const char *from = v[i].iov_base;
		for (uint64_t left = v[i].iov_len; left;) {
			unsigned n = left < BOUNCE - have ? (unsigned)left : BOUNCE - have;
			memcpy(b->bounce + have, from, n);
			have += n;
			from += n;
			left -= n;
			if (have == BOUNCE) {
				if (write_out(b, off, b->bounce, have))
					return -1;
				off += have;
				have = 0;
			}
		}
	}
	return have ? write_out(b, off, b->bounce, have) : 0;
}

/* As transfer: with both locks, the cache's is free while the card works. */
static int sync_segments(struct nx2_blk *b)
{
	int failed = 0;
	nx2_mutex_unlock(&b->cache);
	for (int i = 0; i < b->nseg && !failed; i++) {
		struct seg *s = &b->seg[i];
		if (!s->dirty)
			continue;
		if (fsync(s->fd)) {
			failed = 1;
			NX2_LOGE(BLK, 11011, "%s segment %d: fsync failed (errno %d)", b->base, i, errno);
		} else {
			s->dirty = 0;
		}
	}
	nx2_mutex_lock(&b->cache);
	b->errors += failed;
	return failed ? -1 : 0;
}

static int flush_all(struct nx2_blk *b)
{
	if (sync_segments(b))
		return -1;
	crash_flushed();
	if (!b->held)
		return 0;
	struct line *l = b->data ? lookup(b, 0) : NULL;
	if (l)
		l->start = l->end = 0;
	if (transfer(b, 1, 0, b->super, SUPER, 0) || sync_segments(b))
		return -1;
	crash_flushed();
	b->held = 0;
	b->super_bytes = nx2_ext4_bytes((const unsigned char *)b->super + 1024);
	return 0;
}

static int perform_request(struct lkl_disk disk, struct lkl_blk_req *req)
{
	struct nx2_blk *b = disk.handle;
	uint64_t off = req->sector * 512ULL;
	switch (req->type) {
	case LKL_DEV_BLK_TYPE_READ:
	case LKL_DEV_BLK_TYPE_WRITE: {
		int w = req->type == LKL_DEV_BLK_TYPE_WRITE;
		if (w && b->readonly)
			return LKL_DEV_BLK_STATUS_IOERR;
		uint64_t left = 0;
		if (req->sector > b->capacity / 512)
			return LKL_DEV_BLK_STATUS_IOERR;
		for (int i = 0; i < req->count; i++) {
			if (req->buf[i].iov_len > b->capacity - off - left)
				return LKL_DEV_BLK_STATUS_IOERR;
			left += req->buf[i].iov_len;
		}
		/* Invalidate before any write, even if it later fails partway. */
		if (w && b->data && left)
			for (uint64_t tag = off / CHUNK; tag <= (off + left - 1) / CHUNK; tag++) {
				struct line *l = lookup(b, tag);
				if (l)
					l->start = l->end = 0;
			}
		if (w) {
#ifdef NX2_SIM
			if (getenv("NX2SIM_DIRECT_WRITE")) {
				uint64_t at = off;
				for (int i = 0; i < req->count; at += req->buf[i++].iov_len)
					if (transfer(b, 1, at, req->buf[i].iov_base, req->buf[i].iov_len, 0))
						return LKL_DEV_BLK_STATUS_IOERR;
			} else
#endif
			if (left && write_gathered(b, off, req->buf, req->count))
				return LKL_DEV_BLK_STATUS_IOERR;
			b->wbytes += left;
			off += left;
		}
		for (int i = 0; !w && i < req->count; i++) {
			char *buf = req->buf[i].iov_base;
			uint64_t n = req->buf[i].iov_len;
			if (b->data ? cached_read(b, off, buf, n, left) : read_bounced(b, off, buf, n))
				return LKL_DEV_BLK_STATUS_IOERR;
			if (b->held && off < SUPER)   /* what the card does not have yet */
				memcpy(buf, b->super + off, n < SUPER - off ? n : SUPER - off);
			off += n;
			left -= n;
			b->rbytes += n;
		}
		b->next_read = w ? 0 : off;
		if (w) b->writes++; else b->reads++;
		return LKL_DEV_BLK_STATUS_OK;
	}
	case LKL_DEV_BLK_TYPE_FLUSH:
	case LKL_DEV_BLK_TYPE_FLUSH_OUT:
		b->flushes++;
		return flush_all(b) ? LKL_DEV_BLK_STATUS_IOERR : LKL_DEV_BLK_STATUS_OK;
	default:
		return LKL_DEV_BLK_STATUS_UNSUP;
	}
}

/* The counters as of the last finished request (caller holds the cache's lock).
 * The program's main loop reads them: it must not wait for the card. */
static void publish(struct nx2_blk *b)
{
	nx2_mutex_lock(&b->stat_lock);
#ifdef NX2_SIM
	b->stat = (struct nx2_blk_stats){ b->reads, b->writes, b->flushes, b->rbytes, b->wbytes,
					  b->errors, b->service_ns, b->delay_ns,
					  b->hits, b->misses, b->card_reads, b->card_bytes, b->cache_size, b->card_requests, b->card_ns };
#else
	b->stat = (struct nx2_blk_stats){ b->reads, b->writes, b->flushes, b->rbytes, b->wbytes,
					  b->errors, 0, 0,
					  b->hits, b->misses, b->card_reads, b->card_bytes, b->cache_size, b->card_reads, b->card_ns };
#endif
	nx2_mutex_unlock(&b->stat_lock);
}

/* One card, one queue. The deadline includes actual host I/O, and latency
 * is per virtio request (also flush), independent of the iovec split. */
static struct nx2_blk *primary_blk, *disks[2];

static int request(struct lkl_disk disk, struct lkl_blk_req *req)
{
	struct nx2_blk *b = disk.handle;
	uint64_t t_lock0 = nx2h_monotonic_ns();
	nx2_mutex_lock(&b->queue);
	uint64_t lock_us = (nx2h_monotonic_ns() - t_lock0) / 1000ULL;
	if (lock_us >= 2000ULL)
		nx2prof_note_wait("blk_queue_lock", lock_us);
	nx2_mutex_lock(&b->cache);
#ifdef NX2_SIM
	if (nx2sim_io_error()) {
		b->errors++;
		publish(b);
		nx2_mutex_unlock(&b->cache);
		nx2_mutex_unlock(&b->queue);
		NX2_LOGE(BLK, 11010, "simulated SD failure type %u sector %llu (errno %d)",
			 req->type, req->sector, EIO);
		errno = EIO;
		return LKL_DEV_BLK_STATUS_IOERR;
	}
#endif
	uint64_t start = nx2h_monotonic_ns(), before = b->own_bytes + b->wbytes;
#ifdef NX2_SIM
	const uint64_t reads = b->own_reads;
	if (req->type == LKL_DEV_BLK_TYPE_READ) {
		uint64_t len = 0;
		for (int i = 0; i < (int)req->count; i++)
			len += req->buf[i].iov_len;
		trace_read(b, req->sector * 512, len, "r");
	}
#endif
	int rc = perform_request(disk, req);
	uint64_t bytes = b->own_bytes + b->wbytes - before;
	int card = req->type != LKL_DEV_BLK_TYPE_READ || bytes;
	uint64_t elapsed = nx2h_monotonic_ns() - start;
	if (card && elapsed >= 15000000ULL)
		nx2prof_note_wait(req->type == LKL_DEV_BLK_TYPE_READ ? "sd_card_read" : "sd_card_write_flush",
				  elapsed / 1000ULL);
#ifdef NX2_SIM
	b->card_requests += card;
	uint64_t ns = (card ? b->lat_us * 1000 : 0) + (b->own_reads - reads) * b->read_us * 1000;
	if (b->mbps)
		ns += (bytes * 1000 + b->mbps - 1) / b->mbps; /* decimal MB/s */
	if (elapsed < ns) {
		b->delay_ns += ns - elapsed;
		nx2_mutex_unlock(&b->cache);
		nx2h_sleep_ns(ns - elapsed);
		nx2_mutex_lock(&b->cache);
		elapsed = nx2h_monotonic_ns() - start;
	}
	b->service_ns += elapsed;
#endif
	publish(b);
	nx2_mutex_unlock(&b->cache);
	nx2_mutex_unlock(&b->queue);
	return rc;
}

void nx2_blk_stats(struct nx2_blk *b, struct nx2_blk_stats *s)
{
	if (!b || !s)
		return;
	if (nx2_mutex_trylock(&b->cache)) {
		publish(b);
		nx2_mutex_unlock(&b->cache);
	}
	nx2_mutex_lock(&b->stat_lock);
	*s = b->stat;
	nx2_mutex_unlock(&b->stat_lock);
}

/* Takes the lines of the start out of the cache. Their memory, or NULL: *busy says that the card writes to one. Lock held. */
static char *boot_lines(struct nx2_blk *b, uint64_t *size, int *busy)
{
	char *data = b->boot_data;
	const uint64_t bytes = b->boot_bytes;
	*busy = 0;
	*size = bytes;
	for (uint64_t i = (b->cache_size - bytes) / CHUNK; data && i < b->cache_size / CHUNK; i++)
		if (b->lines[i].busy) {
			*busy = 1;
			return NULL;
		}
	if (!data)
		return NULL;
	if (b->ahead)
		b->ahead->stop = 1;
	/* Whoever uses a line without the lock has marked it as busy. These
	 * lines contain no pending writes. Keep the remaining LRU intact. */
	unsigned count = b->cache_size / CHUNK;
	for (unsigned i = count - bytes / CHUNK; i < count; i++) {
		struct line *l = b->lines + i;
		struct line **pp = &b->buckets[l->tag % BUCKETS];
		while (*pp && *pp != l)
			pp = &(*pp)->hash;
		if (*pp)
			*pp = l->hash;
		if (l->prev)
			l->prev->next = l->next;
		else
			b->head = l->next;
		if (l->next)
			l->next->prev = l->prev;
		else
			b->tail = l->prev;
		l->data = NULL;
	}
	b->cache_size -= bytes;
	b->boot_bytes = 0;
	b->boot_data = NULL;
	return data;
}

int nx2_blk_trim_boot(struct nx2_blk *b)
{
	uint64_t bytes;
	int busy;
	if (!b || !nx2_mutex_trylock(&b->cache))
		return 0;
	char *data = boot_lines(b, &bytes, &busy);
	if (data)
		publish(b);
	nx2_mutex_unlock(&b->cache);
	if (data) {
		nx2h_stage_free(data, bytes);
		NX2_LOGI(BLK, 11064, "boot read cache returned %llu MiB", (unsigned long long)(bytes >> 20));
	}
	return !busy;
}

int nx2_blk_settle(struct nx2_blk *b)
{
	unsigned char super[NX2_PACK_SUPER];
	char path[300];
	const char *why = NULL;
	if (!b || b->kept || !(b->boot_data || b->keeps))
		return 1;
	const size_t l = strlen(b->base);
	struct kept *k = l >= 5 && !strcmp(b->base + l - 5, "/root") ? calloc(1, sizeof(*k)) : NULL;
	if (k) {
		snprintf(path, sizeof(path), "%.*sapps.pak", (int)(l - 4), b->base);
		nx2_mutex_lock(&b->queue);
		nx2_mutex_lock(&b->cache);
		const int there = !cached_read(b, 1024, (char *)super, sizeof(super), sizeof(super));
		nx2_mutex_unlock(&b->cache);
		nx2_mutex_unlock(&b->queue);
		k->b = b;
		k->chunks = (unsigned)((b->capacity + CHUNK - 1) / CHUNK);
		k->pack = there ? nx2_pack_open(path, super, &why) : NULL;
		k->piece = k->pack && nx2_pack_pieces(k->pack) < UINT16_MAX ? calloc(k->chunks, sizeof(*k->piece)) : NULL;
		if (why)
			NX2_LOGW(BLK, 11065, "%s is not used: %s", path, why);
	}
	if (!k || !k->piece) {
		kept_free(k);
		return nx2_blk_trim_boot(b);
	}
	int busy = 1;
	if (b->keeps) {                       /* again, after nx2_blk_let_go */
		k->size = b->keeps;
		k->memory = nx2h_stage_alloc(k->size);
		if (k->memory) {
			nx2_mutex_lock(&b->cache);
			b->kept = k;
			nx2_mutex_unlock(&b->cache);
		}
	} else if (nx2_mutex_trylock(&b->cache)) {
		k->memory = (unsigned char *)boot_lines(b, &k->size, &busy);
		if (k->memory) {
			b->kept = k;
			b->keeps = k->size;
			publish(b);
		}
		nx2_mutex_unlock(&b->cache);
	}
	if (!k->memory) {
		kept_free(k);
		return !busy;
	}
	k->runs = !nx2h_thread_create(&k->thread, kept_main, k, NULL, 128 * 1024, -1);
	if (!k->runs)
		NX2_LOGW(BLK, 11065, "no thread for what every program reads, it is read as it is needed");
	return 1;
}

int nx2_blk_let_go(struct nx2_blk *b)
{
	if (!b || !b->kept || !b->kept->ready || !nx2_mutex_trylock(&b->cache))
		return 0;
	struct kept *k = b->kept;
	const int free_now = !k->users;
	if (free_now)
		b->kept = NULL;
	nx2_mutex_unlock(&b->cache);
	if (!free_now)
		return 0;
	if (k->runs)
		nx2h_thread_join(k->thread);
	const uint64_t size = k->size;
	nx2h_stage_free(k->memory, k->size);
	kept_free(k);
	NX2_LOGI(BLK, 11067, "what every program reads gives its %llu MiB to whoever needs them", (unsigned long long)(size >> 20));
	return 1;
}

int nx2_blk_global_stats(struct nx2_blk_stats *s)
{
	struct nx2_blk *b = __atomic_load_n(&primary_blk, __ATOMIC_ACQUIRE);
	if (!b || !s)
		return -1;
	nx2_blk_stats(b, s);
	return 0;
}

struct lkl_dev_blk_ops lkl_dev_blk_ops = {
	.get_capacity = get_capacity,
	.request = request,
};

int nx2_blk_add(struct nx2_blk *b)
{
	struct lkl_disk d = { .handle = b, .ops = &lkl_dev_blk_ops };
	int id = nx2_vblk_add(d);
	if (id < 0)
		NX2_LOGE(BLK, 11004, "disk device failed: %d", id);
	else if (!id)
		__atomic_store_n(&primary_blk, b, __ATOMIC_RELEASE);
	if (id >= 0 && id < 2)
		disks[id] = b;
	return id;
}

struct nx2_blk *nx2_blk_primary(void) { return __atomic_load_n(&primary_blk, __ATOMIC_ACQUIRE); }

/* "/dev/vda" is the first that was added */
struct nx2_blk *nx2_blk_of(const char *dev)
{
	const unsigned i = (unsigned)dev[strlen(dev) - 1] - 'a';
	return i < 2 ? disks[i] : NULL;
}

int nx2_blk_readonly(const struct nx2_blk *b) { return b->readonly; }

void nx2_blk_shape(struct nx2_blk *b, struct nx2_blk_shape *s)
{
	nx2_mutex_lock(&b->cache);
	*s = (struct nx2_blk_shape){ .segment = b->seg_size, .capacity = b->capacity, .fs = b->fs_bytes,
				     .most = (uint64_t)MAXSEG * b->seg_size };
	nx2_mutex_unlock(&b->cache);
}

/* The new segment gets its name only when it has its full size on the card:
 * whatever ends this program in between, the disk is as it was. It takes its
 * place in pieces, as the card serves nobody else meanwhile. The blocks hold
 * what was there before; ext4 reads none that it has not written. */
#define PIECE (64ULL << 20)
int nx2_blk_extend(struct nx2_blk *b, const volatile int *stop)
{
	int i = b->nseg, rc = 0;   /* one caller at a time: nobody else adds segments */
	if (b->readonly || i >= MAXSEG || b->capacity != (uint64_t)i * b->seg_size)
		return -EINVAL;
	char part[300], path[300];
	snprintf(part, sizeof(part), "%s.grow", b->base);
	seg_path(b, i, path, sizeof(path));
	int fd = open(part, O_RDWR | O_CREAT | O_TRUNC, 0644);
	if (fd < 0)
		return errno ? -errno : -EIO;
	for (uint64_t size = 0; !rc && size < b->seg_size;) {
		size = b->seg_size - size > PIECE ? size + PIECE : b->seg_size;
		if (stop && *stop)
			rc = -ECANCELED;
		else if (ftruncate(fd, (off_t)size))
			rc = errno ? -errno : -EIO;
#ifdef NX2_SIM   /* as on FAT32: no holes, the whole size is taken from the card */
		else if (getenv("NX2SIM_SD_SOLID"))
			rc = -posix_fallocate(fd, 0, (off_t)size);
#endif
	}
	struct stat sb;
	if (!rc && (fsync(fd) || fstat(fd, &sb) || (uint64_t)sb.st_size != b->seg_size))
		rc = -EIO;
	if (close(fd) && !rc)
		rc = -EIO;
	/* Horizon renames only closed files */
	if (!rc && rename(part, path))
		rc = errno ? -errno : -EIO;
	if (rc) {
		unlink(part);
		return rc;
	}
	nx2_mutex_lock(&b->queue);
	nx2_mutex_lock(&b->cache);
	b->seg[i] = (struct seg){ .fd = -1 };
	b->nseg = i + 1;
	/* the name is on the card before anybody relies on it */
	fd = seg_fd(b, i);
	if (fd < 0 || fsync(fd) || fstat(fd, &sb) || (uint64_t)sb.st_size != b->seg_size) {
		if (fd >= 0) {
			close(fd);
			b->open_now--;
		}
		b->nseg = i;
		rc = -EIO;
	} else {
		b->capacity += b->seg_size;
#ifdef NX2_SIM
		b->extended = 1;
#endif
	}
	nx2_mutex_unlock(&b->cache);
	nx2_mutex_unlock(&b->queue);
	if (rc)
		unlink(path);
	return rc;
}

void nx2_blk_report(struct nx2_blk *b)
{
	nx2_mutex_lock(&b->cache);
	NX2_LOGI(BLK, 11020, "%s: reads=%llu (%llu MiB) writes=%llu (%llu MiB) flushes=%llu errors=%llu", b->base,
		 (unsigned long long)b->reads, (unsigned long long)(b->rbytes >> 20), (unsigned long long)b->writes,
		 (unsigned long long)(b->wbytes >> 20), (unsigned long long)b->flushes, (unsigned long long)b->errors);
	NX2_LOGI(BLK, 11021, "cache=%llu KiB hits=%llu misses=%llu card reads=%llu (%llu KiB)",
		 (unsigned long long)(b->cache_size >> 10), (unsigned long long)b->hits,
		 (unsigned long long)b->misses, (unsigned long long)b->card_reads,
		 (unsigned long long)(b->card_bytes >> 10));
	if (b->kept)
		NX2_LOGI(BLK, 11066, "from what every program reads %llu pieces were needed so far", (unsigned long long)b->kept->used);
	nx2_mutex_unlock(&b->cache);
}

void nx2_blk_close(struct nx2_blk *b)
{
	ahead_stop(b);
	if (b->kept && b->kept->runs) {
		b->kept->stop = 1;
		nx2h_thread_join(b->kept->thread);
	}
#ifdef NX2_SIM
	if (b->record) {
		FILE *f = fopen(getenv("NX2SIM_BLK_RECORD"), "wb");
		if (!f || fwrite(b->record, sizeof(*b->record), b->nrecord, f) != b->nrecord ||   /* first the numbers, then the times */
		    fwrite(b->record_ms, sizeof(*b->record_ms), b->nrecord, f) != b->nrecord)
			NX2_LOGE(BLK, 11063, "the list of the start could not be written");
		if (f)
			fclose(f);
		free(b->record);
		free(b->recorded);
		free(b->record_ms);
	}
#endif
	for (int i = 0; i < 2; i++)
		if (disks[i] == b)
			disks[i] = NULL;
	if (__atomic_load_n(&primary_blk, __ATOMIC_ACQUIRE) == b)
		__atomic_store_n(&primary_blk, NULL, __ATOMIC_RELEASE);
	nx2_vblk_stop();
	nx2_mutex_lock(&b->cache);
	flush_all(b);
	nx2_mutex_unlock(&b->cache);
	for (int i = 0; i < b->nseg; i++)
		if (b->seg[i].fd >= 0)
			close(b->seg[i].fd);
	if (b->boot_data)
		nx2h_stage_free(b->boot_data, b->boot_bytes);
	if (b->kept)
		nx2h_stage_free(b->kept->memory, b->kept->size);
	kept_free(b->kept);
	if (b->data)
		nx2h_stage_free(b->data, b->cache_size - b->boot_bytes);
	if (b->bounce)
		nx2h_stage_free(b->bounce, BOUNCE + SUPER);
	free(b->lines);
	free(b);
}
