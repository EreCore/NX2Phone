/* SPDX-License-Identifier: GPL-2.0-or-later
 * NX2Phone log: files, steps, black box, watchdog, crash reports.
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * One lock guards the line numbers and the files. Whoever writes a K line
 * holds it until the card has the line. The lock knows its owner, so a crash
 * inside the log is noticed and the report takes the way without the lock.
 */
#include "nx2p_log.h"
#include "nx2p_commit.h"
#include "nx2p_plat.h"
#include "nx2flight.h"

#include <string.h>

#define MS 1000000ULL
#define TEXT_MAX 1000              /* longest text of a line; the rest is cut and counted in the line */
#define LINE_MAX_LEN 1200
#define MASTER_BUF 262144            /* two of each, see drain() */
#define CHANNEL_BUF 65536
#ifdef NX2_SWITCH2
#define COLLECT_NS (1000 * MS)    /* fewer SD log flushes contending with guest disk I/O */
#define SNAP_NS (500 * MS)        /* 2 Hz blackbox snapshots instead of 10 Hz */
#else
#define COLLECT_NS (250 * MS)
#define SNAP_NS (100 * MS)
#endif
#define STALL_NS (5000 * MS)
#define RING_LINES 256
#define RING_LEN 640                 /* a line about a fault has its whole trace */
#define SLOTS 128
#define EARLY_BYTES 49152

static const char *const file_names[NX2P_CHANNELS] = {
	"00_preboot.log", "01_runtime_lkl.log", "02_syscalls_ipc.log", "03_gpu_hwaccel.log",
	"04_android_init_logcat.log", "99_crash_dump.log",
};
static const char class_chars[] = "KNM";

/* ---- black box layout: read by tools/analyze ---- */
struct slot {
	uint64_t key;                   /* 0: free */
	uint64_t since;                 /* ns, when op was set */
	uint64_t pc, arg[3];
	uint32_t nr, calls;             /* last system call, how many */
	uint32_t index;
	char name[12];
	char phase[40];
	char op[96];
};
struct box_head {
	char magic[8];                  /* "NX2PBOX1" */
	uint32_t version, head_size, slot_size, slots;   /* slots: how many follow */
	uint64_t number, now, sum;      /* sum: FNV-1a of the slots that follow */
	uint32_t run, line;
	uint64_t mem_used, mem_total, sysres_used, sysres_total;
	char build[40], stage[16];
};
struct box { struct box_head h; struct slot s[SLOTS]; };

struct sink {
	struct plat_file f;
	uint64_t off;
	uint32_t len, size;
	char *buf;
	int dirty;                      /* written since the last flush */
	uint64_t oldest;                /* when the first line entered the buffer */
	char *spare;                    /* takes turns with buf */
	uint32_t left;                  /* bytes in it that are not on the card yet */
};

/* Kept in .data: the start code clears .bss after the first lines may exist. */
static struct {
	uint64_t owner;                 /* key of the thread that holds the lock */
	uint32_t next, early_len, early_lines, early_lost;
	char early[EARLY_BYTES];
} E __attribute__((section(".data"))) = { .next = 1 };

static struct {
	int open, closing, failed_open;
	unsigned run;
	char dir[256], build[40], stage[16], unclean[300], root[200];
	void (*screen)(const char *);
	struct sink master, ch[NX2P_CHANNELS];
	char mbuf[2][MASTER_BUF], cbuf[NX2P_CHANNELS][2][CHANNEL_BUF];
	uint64_t card;                  /* key of the thread that writes the files while lines are gathered */
	int hurry;                      /* a line of class K waits for the card */
	uint64_t cap;
	int full;
	uint64_t lost_open;             /* M lines lost and not yet reported */
	struct nx2p_log_stats st;
	int inject;
	struct plat_file box;
	uint64_t box_number;
	struct box snap;
	volatile int helper_stop;
	uint64_t beat, stalled_since, stall_next;
	void (*on_stall)(unsigned seconds);
	int watch;
	char ring[RING_LINES][RING_LEN];
	uint32_t ring_next;
	uint64_t crash_owner;
	uint64_t crash_off;
	uint32_t crashes;
} L;

static struct slot slots[SLOTS];
static uint32_t slot_count;

/* ---- time ---- */
uint64_t nx2p_now_ns(void)
{
	uint64_t first = plat_first_ns(), now = plat_now_ns();
	return now > first ? now - first : 0;
}

/* ---- lock ---- */
enum { GOT = 1, MINE = 0, LATE = -1 };
static int take(uint64_t *owner, uint64_t patience_ns)
{
	uint64_t me = plat_thread_key(), t0 = 0;
	for (;;) {
		uint64_t free = 0;
		if (__atomic_compare_exchange_n(owner, &free, me, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
			return GOT;
		if (free == me)
			return MINE;
		uint64_t now = plat_now_ns();
		if (!t0)
			t0 = now;
		if (now - t0 > patience_ns)
			return LATE;
		plat_sleep_ns(50000);
	}
}
static int lock_try(uint64_t patience_ns) { return take(&E.owner, patience_ns); }
static void unlock(void) { __atomic_store_n(&E.owner, 0, __ATOMIC_RELEASE); }
/* Who writes to the files. While lines are gathered it is taken before the lock
 * above, never while holding that. */
static int card_try(uint64_t patience_ns) { return take(&L.card, patience_ns); }
static void card_free(void) { __atomic_store_n(&L.card, 0, __ATOMIC_RELEASE); }

/* ---- thread slots ---- */
static struct slot *slot_find(int make)
{
	uint64_t me = plat_thread_key();
	uint32_t n = __atomic_load_n(&slot_count, __ATOMIC_ACQUIRE);
	for (uint32_t i = 0; i < n && i < SLOTS; i++)
		if (__atomic_load_n(&slots[i].key, __ATOMIC_ACQUIRE) == me)
			return &slots[i];
	if (!make)
		return NULL;
	for (uint32_t i = 0; i < SLOTS; i++) {
		uint64_t none = 0;
		if (!__atomic_compare_exchange_n(&slots[i].key, &none, me, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
			continue;
		struct slot *s = &slots[i];
		s->since = nx2p_now_ns();
		s->pc = s->arg[0] = s->arg[1] = s->arg[2] = 0;
		s->nr = s->calls = 0;
		s->index = i;
		s->phase[0] = s->op[0] = 0;
		nx2p_snprintf(s->name, sizeof(s->name), "t%u", i);
		for (n = __atomic_load_n(&slot_count, __ATOMIC_RELAXED);
		     n < i + 1 && !__atomic_compare_exchange_n(&slot_count, &n, i + 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED); ) { }
		return s;
	}
	return NULL;   /* more than 128 at once: logged without a name, not in the black box */
}

static void copy(char *to, size_t size, const char *from)
{
	size_t i = 0;
	for (; from && from[i] && i + 1 < size; i++)
		to[i] = from[i];
	to[i] = 0;
}

void nx2p_thread_name(const char *name)
{
	struct slot *s = slot_find(1);
	if (s)
		copy(s->name, sizeof(s->name), name);
}

void nx2p_thread_done(void)
{
	struct slot *s = slot_find(0);
	if (s)
		__atomic_store_n(&s->key, 0, __ATOMIC_RELEASE);
}

static void note_text(const char *phase, const char *text)
{
	struct slot *s = slot_find(1);
	if (!s)
		return;
	if (phase)
		copy(s->phase, sizeof(s->phase), phase);
	copy(s->op, sizeof(s->op), text);
	__atomic_store_n(&s->since, nx2p_now_ns(), __ATOMIC_RELEASE);
}

void nx2p_note(const char *fmt, ...)
{
	char t[96];
	va_list ap;
	va_start(ap, fmt);
	nx2p_vsnprintf(t, sizeof(t), fmt, ap);
	va_end(ap);
	note_text(NULL, t);
}

void nx2p_note_call(uint32_t nr, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t pc)
{
	struct slot *s = slot_find(1);
	if (!s)
		return;
	s->nr = nr;
	s->arg[0] = a0;
	s->arg[1] = a1;
	s->arg[2] = a2;
	s->pc = pc;
	s->calls++;
	__atomic_store_n(&s->since, nx2p_now_ns(), __ATOMIC_RELEASE);
}

/* ---- writing, lock held ---- */
static int slow_ms;             /* tests: every write takes that much longer */
static uint32_t raw_write(struct plat_file *f, uint64_t off, const void *p, size_t n, int flush)
{
	if (slow_ms)
		plat_sleep_ns((uint64_t)slow_ms * MS);
	if (L.inject > 0) {
		L.inject--;
		return 0xdead;
	}
	uint64_t t = flush ? plat_now_ns() : 0;
	uint32_t e = plat_write(f, off, p, n, flush);
	if (flush && !e) {
		t = plat_now_ns() - t;
		L.st.flushes++;
		if (t > L.st.slowest_flush_ns)
			L.st.slowest_flush_ns = t;
	}
	return e;
}

static void write_failed(uint32_t e)
{
	L.st.last_error = e;
	/* on the screen at once: the card may never show it */
	if ((L.st.write_errors++ & 63) == 0 && L.screen) {
		char b[120];
		nx2p_snprintf(b, sizeof(b), "LOG: writing to the card failed (%#x), %llu times so far", e,
			      (unsigned long long)L.st.write_errors);
		L.screen(b);
	}
}

/* Buffer to file, nobody else logs or writes meanwhile. On an error the buffer
 * keeps its lines for the next try. */
static void sink_out(struct sink *s, int flush)
{
	if (!s->f.open)
		return;
	uint32_t e = 0;
	if (s->left && !(e = raw_write(&s->f, s->off, s->spare, s->left, 0))) {
		s->off += s->left;
		L.st.bytes += s->left;
		s->left = 0;
		s->dirty = 1;
	}
	if (e) {
		write_failed(e);
		return;
	}
	if (s->len) {
		e = raw_write(&s->f, s->off, s->buf, s->len, flush);
		if (!e) {
			s->off += s->len;
			L.st.bytes += s->len;
			s->len = 0;
			s->dirty = !flush;
		}
	} else if (flush && s->dirty) {
		uint64_t t = plat_now_ns();
		e = L.inject > 0 ? (L.inject--, 0xdeadu) : plat_flush(&s->f);
		if (!e) {
			s->dirty = 0;
			L.st.flushes++;
			t = plat_now_ns() - t;
			if (t > L.st.slowest_flush_ns)
				L.st.slowest_flush_ns = t;
		}
	}
	if (e)
		write_failed(e);
}

static int gather, quiet;

/* The same while others go on logging: they fill the other buffer meanwhile. A
 * write takes 3 ms, some take 600, and whoever wanted to log one line in that
 * time stood still for as long: the picture, the buttons, the game (run 0044).
 * The caller has the card and not the lock. */
static void drain(struct sink *s, int flush)
{
	if (!s->f.open)
		return;
	for (int turn = 0; turn < 2; turn++) {
		if (!s->left) {
			const int got = lock_try(3000 * MS);
			char *b = s->buf;
			s->buf = s->spare;
			s->spare = b;
			s->left = s->len;
			s->len = 0;
			if (got == GOT)
				unlock();
		}
		if (!s->left)
			break;
		const uint32_t e = raw_write(&s->f, s->off, s->spare, s->left, 0);
		if (e) {
			write_failed(e);
			return;
		}
		s->off += s->left;
		L.st.bytes += s->left;
		s->left = 0;
		s->dirty = 1;
	}
	if (flush && s->dirty) {
		uint64_t t = plat_now_ns();
		const uint32_t e = plat_flush(&s->f);
		if (e) {
			write_failed(e);
			return;
		}
		t = plat_now_ns() - t;
		s->dirty = 0;
		L.st.flushes++;
		if (t > L.st.slowest_flush_ns)
			L.st.slowest_flush_ns = t;
	}
}

static void drain_all(int flush)
{
	drain(&L.master, flush);
	for (int i = 0; i < NX2P_CHANNELS; i++)
		drain(&L.ch[i], flush);
}

/* What is due by now. master.log has every line, so only that one hurries; the
 * others are the same lines sorted, and seven small writes hold up whoever
 * reads from the card at that moment more than one large one. */
static void drain_due(int flush, uint64_t now)
{
	drain(&L.master, flush);
	for (int i = 0; i < NX2P_CHANNELS; i++) {
		const uint32_t n = __atomic_load_n(&L.ch[i].len, __ATOMIC_RELAXED);
		if (n > CHANNEL_BUF / 2 || (n && now - L.ch[i].oldest > 5000 * MS))
			drain(&L.ch[i], 0);
	}
}

/* Before a line when the buffers fill faster than the log's own thread comes round. */
static void relief(void)
{
	for (int i = 0; i < 200 && __atomic_load_n(&L.master.len, __ATOMIC_RELAXED) > MASTER_BUF / 4 * 3; i++) {
		const int got = card_try(0);
		if (got == MINE)
			return;
		if (got == GOT) {
			drain_due(0, plat_now_ns());
			card_free();
			return;
		}
		plat_sleep_ns(MS);
	}
}

/* 0: the line is in the buffer or in the file; -1: no room, the card does not take it */
static int sink_add(struct sink *s, const char *line, size_t n)
{
	if (s->len + n > s->size && !gather)
		sink_out(s, 0);
	if (s->len + n > s->size)
		return -1;
	if (!s->len)
		s->oldest = plat_now_ns();
	memcpy(s->buf + s->len, line, n);
	s->len += (uint32_t)n;
	return 0;
}

static size_t line_make(char *out, uint32_t number, uint64_t t, int cls, const char *thread, const char *phase,
			const char *verb, const char *text)
{
	int n = nx2p_snprintf(out, LINE_MAX_LEN, "[%5llu.%06llu] #%06u %c %-7.7s %-20s %-6s %s\n",
			      (unsigned long long)(t / 1000000000ULL), (unsigned long long)(t / 1000 % 1000000), number,
			      class_chars[cls], thread, phase, verb, text);
	if (n >= LINE_MAX_LEN) {
		n = LINE_MAX_LEN - 1;
		out[n - 1] = '\n';
	}
	return (size_t)n;
}

void nx2p_log_gather(int on)
{
	on = !!on;
	const int card = card_try(3000 * MS), got = lock_try(3000 * MS);
	const int was = gather;
	if (was && !on)
		sink_out(&L.master, 0);
	for (int i = 0; was && !on && i < NX2P_CHANNELS; i++)
		sink_out(&L.ch[i], 0);
	__atomic_store_n(&gather, on, __ATOMIC_RELEASE);
	if (got == GOT)
		unlock();
	if (card == GOT)
		card_free();
	if (was != on)
		nx2p_log(NX2P_RUNTIME, NX2P_K, "LOG", "INFO", on ? "nobody waits for the card any more: all lines are collected, and written by the log's own thread"
								 : "lines of class K and N are written at once again");
}

void nx2p_log_quiet(int on) { __atomic_store_n(&quiet, !!on, __ATOMIC_RELEASE); }

/* ---- the ring for a reader that follows along (nx2p_log_tee) ---- */
static struct {
	char *buf;
	size_t size;
	uint64_t end;                   /* bytes put in since it was opened */
} tee;

static void tee_put(const char *line, size_t n)
{
	if (!tee.buf || n > tee.size)
		return;
	const size_t at = (size_t)(tee.end % tee.size), first = n < tee.size - at ? n : tee.size - at;
	memcpy(tee.buf + at, line, first);
	memcpy(tee.buf, line + first, n - first);
	tee.end += n;
}

void nx2p_log_tee(char *buf, size_t size)
{
	int got = lock_try(3000 * MS);
	tee.buf = buf;
	tee.size = size;
	tee.end = 0;
	if (got == GOT)
		unlock();
}

size_t nx2p_log_tee_read(uint64_t off, char *out, size_t size, uint64_t *from, uint64_t *end)
{
	size_t n = 0;
	int got = lock_try(3000 * MS);
	*from = *end = tee.buf ? tee.end : 0;
	if (tee.buf && got == GOT && off < tee.end) {
		const uint64_t oldest = tee.end > tee.size ? tee.end - tee.size : 0;
		uint64_t a = off < oldest ? oldest : off;
		if (a != off)   /* the first line in the ring is cut: go on with the next */
			while (a < tee.end && tee.buf[a++ % tee.size] != '\n')
				;
		n = tee.end - a < size ? (size_t)(tee.end - a) : size;
		const size_t at = (size_t)(a % tee.size), first = n < tee.size - at ? n : tee.size - at;
		memcpy(out, tee.buf + at, first);
		memcpy(out + first, tee.buf, n - first);
		if (a + n < tee.end)    /* more than fits: end with a whole line */
			while (n && out[n - 1] != '\n')
				n--;
		*from = a;
	}
	if (got == GOT)
		unlock();
	return n;
}

static void line_out(int channel, int cls, const char *line, size_t n)
{
	tee_put(line, n);
	int bad = sink_add(&L.master, line, n);
	if (channel >= 0 && channel < NX2P_CHANNELS)
		(void)sink_add(&L.ch[channel], line, n);   /* a loss is counted once, by master.log */
	if (bad) {
		L.st.lost++;
		L.lost_open++;
	}
	if (gather) {
		if (cls == NX2P_K)
			__atomic_store_n(&L.hurry, 1, __ATOMIC_RELAXED);
		return;
	}
	if (cls == NX2P_M && L.master.len < MASTER_BUF / 4 * 3)
		return;
	int flush = cls == NX2P_K;
	sink_out(&L.master, flush);
	if (channel >= 0 && channel < NX2P_CHANNELS)
		sink_out(&L.ch[channel], flush);
}

static void ring_put(const char *line, size_t n)
{
	char *r = L.ring[L.ring_next++ % RING_LINES];
	if (n && line[n - 1] == '\n')
		n--;
	if (n >= RING_LEN)
		n = RING_LEN - 1;
	memcpy(r, line, n);
	r[n] = 0;
}

/* one line of text without control characters; lock held (or lone survivor) */
static void one_line(int channel, int cls, uint64_t t, const char *thread, const char *phase, const char *verb,
		     const char *text)
{
	char line[LINE_MAX_LEN];
	if (L.lost_open && L.open) {
		char b[80];
		uint64_t n = L.lost_open;
		L.lost_open = 0;
		nx2p_snprintf(b, sizeof(b), "%llu lines could not be written", (unsigned long long)n);
		one_line(channel, NX2P_K, t, thread, "LOG", "LOST", b);
	}
	if (L.open && !L.full && L.st.bytes > L.cap) {
		L.full = 1;
		one_line(channel, NX2P_K, t, thread, "LOG", "WARN", "this run reached its size limit: collected lines (class M) are only counted from here on");
	}
	if (L.full && cls == NX2P_M) {
		L.st.lost++;
		return;
	}
	size_t n = line_make(line, E.next++, t, cls, thread, phase, verb, text);
	L.st.lines++;
	ring_put(line, n);
	if (L.open) {
		line_out(channel, cls, line, n);
	} else {
		/* record: channel, class, length, text */
		if (E.early_len + n + 4 <= EARLY_BYTES) {
			char *e = E.early + E.early_len;
			e[0] = (char)channel;
			e[1] = (char)cls;
			e[2] = (char)(n & 255);
			e[3] = (char)(n >> 8);
			memcpy(e + 4, line, n);
			E.early_len += (uint32_t)n + 4;
			E.early_lines++;
		} else {
			E.early_lost++;
		}
	}
	if (cls == NX2P_K && L.screen) {
		if (n && line[n - 1] == '\n')
			line[n - 1] = 0;
		/* without the number, the class and the thread */
		char s[RING_LEN];
		nx2p_snprintf(s, sizeof(s), "%.14s %s %s %s", line, phase, verb, text);
		L.screen(s);
	}
}

static void emit(int channel, int cls, const char *phase, const char *verb, const char *text)
{
	uint64_t t = nx2p_now_ns();
	struct slot *s = slot_find(1);
	const char *thread = s ? s->name : "?";
	if (__atomic_load_n(&gather, __ATOMIC_RELAXED) && __atomic_load_n(&L.master.len, __ATOMIC_RELAXED) > MASTER_BUF / 4 * 3)
		relief();
	int got = lock_try(3000 * MS);
	/* MINE: the log itself crashed or was interrupted by a crash; LATE: the
	 * owner is gone. The line is worth more than the order of the file. */
	const char *p = text;
	do {
		char part[TEXT_MAX + 32];
		size_t n = 0;
		while (*p && *p != '\n' && n < TEXT_MAX) {
			unsigned char c = (unsigned char)*p++;
			part[n++] = c == '\t' ? ' ' : c < 0x20 || c == 0x7f ? '?' : (char)c;
		}
		part[n] = 0;
		if (*p && *p != '\n') {
			size_t more = strcspn(p, "\n");
			nx2p_snprintf(part + n, sizeof(part) - n, " ...(+%zu)", more);
			p += more;
		}
		one_line(channel, cls, t, thread, phase, verb, part);
		if (*p == '\n')
			p++;
	} while (*p);
	if (got == GOT)
		unlock();
}

void nx2p_vlog(int channel, int cls, const char *phase, const char *verb, const char *fmt, va_list ap)
{
	char text[2048];
	if (cls != NX2P_K && __atomic_load_n(&quiet, __ATOMIC_RELAXED))
		return;
	int n = nx2p_vsnprintf(text, sizeof(text), fmt, ap);
	if (n >= (int)sizeof(text))
		nx2p_snprintf(text + sizeof(text) - 24, 24, " ...(+%d)", n - (int)sizeof(text) + 24);
	emit(channel, cls, phase, verb, text);
}

void nx2p_log(int channel, int cls, const char *phase, const char *verb, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	nx2p_vlog(channel, cls, phase, verb, fmt, ap);
	va_end(ap);
}

void nx2p_log_flush(void)
{
	if (__atomic_load_n(&gather, __ATOMIC_ACQUIRE)) {
		const int card = card_try(3000 * MS);
		if (L.open && card != LATE)
			drain_all(1);
		if (card == GOT)
			card_free();
		return;
	}
	int got = lock_try(3000 * MS);
	if (L.open) {
		sink_out(&L.master, 1);
		for (int i = 0; i < NX2P_CHANNELS; i++)
			sink_out(&L.ch[i], 1);
	}
	if (got == GOT)
		unlock();
}

/* ---- steps ---- */
void nx2p_begin(struct nx2p_step *s, int channel, const char *phase, const char *fmt, ...)
{
	char text[512];
	va_list ap;
	va_start(ap, fmt);
	nx2p_vsnprintf(text, sizeof(text), fmt, ap);
	va_end(ap);
	s->channel = channel;
	s->phase = phase;
	s->outer = NULL;
	note_text(phase, text);
	emit(channel, NX2P_K, phase, "START", text);
	nx2p_beat();
	s->t0 = plat_now_ns();
}

int nx2p_end(struct nx2p_step *s, int ok, uint64_t ret, const char *fmt, ...)
{
	uint64_t dt = (plat_now_ns() - s->t0) / 1000;
	char text[640];
	int n = nx2p_snprintf(text, sizeof(text), "ret=%#llx dt=%llu.%03llums", (unsigned long long)ret,
			      (unsigned long long)(dt / 1000), (unsigned long long)(dt % 1000));
	if (fmt && *fmt && n > 0 && n + 2 < (int)sizeof(text)) {
		va_list ap;
		text[n++] = ' ';
		va_start(ap, fmt);
		nx2p_vsnprintf(text + n, sizeof(text) - (size_t)n, fmt, ap);
		va_end(ap);
	}
	emit(s->channel, NX2P_K, s->phase, ok ? "OK" : "FAIL", text);
	nx2p_note("%s after %s", ok ? "OK" : "FAIL", s->phase);
	nx2p_beat();
	return ok ? 0 : -1;
}

/* ---- black box and watchdog ---- */
static uint64_t fnv(const void *p, size_t n)
{
	uint64_t h = 0xcbf29ce484222325ULL;
	for (const unsigned char *c = p; n--; c++)
		h = (h ^ *c) * 0x100000001b3ULL;
	return h;
}

#define BOX_AREA 65536ULL   /* two areas, written in turn: one of them is always whole */
static void box_write(void)
{
	_Static_assert(sizeof(struct box) <= BOX_AREA, "the black box outgrew its area");
	struct box *b = &L.snap;
	memcpy(b->h.magic, "NX2PBOX1", 8);
	b->h.version = 1;
	b->h.head_size = sizeof(b->h);
	uint32_t n = __atomic_load_n(&slot_count, __ATOMIC_ACQUIRE);
	if (n > SLOTS)
		n = SLOTS;
	b->h.slot_size = sizeof(struct slot);
	b->h.slots = n;
	b->h.number = ++L.box_number;
	b->h.now = nx2p_now_ns();
	b->h.run = L.run;
	b->h.line = __atomic_load_n(&E.next, __ATOMIC_RELAXED) - 1;
	plat_memory(&b->h.mem_used, &b->h.mem_total, &b->h.sysres_used, &b->h.sysres_total);
	copy(b->h.build, sizeof(b->h.build), L.build);
	copy(b->h.stage, sizeof(b->h.stage), L.stage);
	memcpy(b->s, slots, n * sizeof(struct slot));
	b->h.sum = fnv(b->s, n * sizeof(struct slot));
	uint32_t e = plat_write(&L.box, (L.box_number & 1) * BOX_AREA, b, sizeof(b->h) + n * sizeof(struct slot), 0);
	if (e)
		write_failed(e);
}

int nx2p_box_read(const char *path, void (*line)(const char *text, void *arg), void *arg)
{
	static struct box a;   /* one reader at a time: the start of a program */
	static struct box best;
	char b[420];
	int found = 0;
	for (int i = 0; i < 2; i++) {
		size_t got = 0;
		uint32_t e = plat_read(path, (uint64_t)i * BOX_AREA, &a, sizeof(a), &got);
		const char *why = NULL;
		if (e)
			why = "cannot be read";
		else if (got < sizeof(a.h) || memcmp(a.h.magic, "NX2PBOX1", 8))
			why = "was never written";
		else if (a.h.version != 1 || a.h.head_size != sizeof(a.h) || a.h.slot_size != sizeof(struct slot) || a.h.slots > SLOTS)
			why = "is of another version";
		else if (got < sizeof(a.h) + a.h.slots * sizeof(struct slot) || fnv(a.s, a.h.slots * sizeof(struct slot)) != a.h.sum)
			why = "is not whole";
		if (why) {
			nx2p_snprintf(b, sizeof(b), "black box area %d %s (%#x, %zu bytes)", i, why, e, got);
			line(b, arg);
			continue;
		}
		if (!found || a.h.number > best.h.number)
			memcpy(&best, &a, sizeof(a));
		found = 1;
	}
	if (!found)
		return -1;
	const struct box_head *h = &best.h;
	nx2p_snprintf(b, sizeof(b), "black box: snapshot %llu at %llu.%03llu s, %.39s stage %.15s, last line #%u, memory %llu/%llu MiB, sysres %llu/%llu KiB",
		      (unsigned long long)h->number, (unsigned long long)(h->now / 1000000000ULL), (unsigned long long)(h->now / 1000000 % 1000),
		      h->build, h->stage, h->line, (unsigned long long)(h->mem_used >> 20), (unsigned long long)(h->mem_total >> 20),
		      (unsigned long long)(h->sysres_used >> 10), (unsigned long long)(h->sysres_total >> 10));
	line(b, arg);
	int threads = 0;
	for (uint32_t i = 0; i < h->slots; i++) {
		const struct slot *s = &best.s[i];
		if (!s->key)
			continue;
		threads++;
		nx2p_snprintf(b, sizeof(b), "  %-3u %-11.11s %-24.39s %.95s (for %llu ms, %u calls, last %u (%#llx, %#llx, %#llx) at %#llx)", i, s->name,
			      s->phase, s->op, (unsigned long long)(h->now > s->since ? (h->now - s->since) / MS : 0), s->calls, s->nr,
			      (unsigned long long)s->arg[0], (unsigned long long)s->arg[1], (unsigned long long)s->arg[2], (unsigned long long)s->pc);
		line(b, arg);
	}
	return threads;
}

void nx2p_beat(void) { __atomic_store_n(&L.beat, plat_now_ns(), __ATOMIC_RELEASE); }
void nx2p_on_stall(void (*f)(unsigned seconds)) { __atomic_store_n(&L.on_stall, f, __ATOMIC_RELEASE); }
void nx2p_watch(int on)
{
	nx2p_beat();
	__atomic_store_n(&L.watch, on, __ATOMIC_RELEASE);
}

static void say_threads(int channel, int cls, const char *phase, const char *verb)
{
	uint32_t n = __atomic_load_n(&slot_count, __ATOMIC_ACQUIRE);
	uint64_t now = nx2p_now_ns();
	for (uint32_t i = 0; i < n && i < SLOTS; i++) {
		struct slot s = slots[i];
		if (s.key)
			nx2p_log(channel, cls, phase, verb, "thread %u %s: %s | %s | for %llu ms | last call %u (%#llx, %#llx, %#llx) at %#llx, %u calls",
				 i, s.name, s.phase[0] ? s.phase : "-", s.op[0] ? s.op : "-",
				 (unsigned long long)(now > s.since ? (now - s.since) / MS : 0), s.nr, (unsigned long long)s.arg[0],
				 (unsigned long long)s.arg[1], (unsigned long long)s.arg[2], (unsigned long long)s.pc, s.calls);
	}
}

static void helper(void *arg)
{
	(void)arg;
	nx2p_thread_name("log");
	uint64_t last_snap = 0, last_out = 0;
	while (!__atomic_load_n(&L.helper_stop, __ATOMIC_ACQUIRE)) {
		plat_sleep_ns(20 * MS);
		uint64_t now = plat_now_ns();
		if (now - last_snap >= (__atomic_load_n(&quiet, __ATOMIC_RELAXED) ? 10 * SNAP_NS : SNAP_NS)) {
			last_snap = now;
			nx2p_note("snapshot %llu", (unsigned long long)L.box_number + 1);
			box_write();
		}
		if (__atomic_load_n(&gather, __ATOMIC_ACQUIRE)) {
			const int hurry = __atomic_load_n(&L.hurry, __ATOMIC_RELAXED);
			if ((now - last_out > (hurry ? 200 * MS : COLLECT_NS) || __atomic_load_n(&L.master.len, __ATOMIC_RELAXED) > MASTER_BUF / 2) &&
			    card_try(0) == GOT) {
				last_out = now;
				__atomic_store_n(&L.hurry, 0, __ATOMIC_RELAXED);
				drain_due(hurry, now);
				card_free();
			}
		} else if (lock_try(0) == GOT) {
			if (L.master.len && now - L.master.oldest > COLLECT_NS)
				sink_out(&L.master, 0);
			for (int i = 0; i < NX2P_CHANNELS; i++)
				if (L.ch[i].len && now - L.ch[i].oldest > COLLECT_NS)
					sink_out(&L.ch[i], 0);
			unlock();
		}
		uint64_t beat = __atomic_load_n(&L.beat, __ATOMIC_ACQUIRE);
		if (!__atomic_load_n(&L.watch, __ATOMIC_ACQUIRE) || now < beat + STALL_NS) {
			if (L.stalled_since)
				nx2p_log(NX2P_CRASH, NX2P_K, "WATCHDOG", "INFO", "it goes on, the pause was %llu ms",
					 (unsigned long long)((beat > L.stalled_since ? beat - L.stalled_since : 0) / MS));
			L.stalled_since = 0;
			continue;
		}
		if (!L.stalled_since) {
			L.stalled_since = beat;
			L.stall_next = 0;
		}
		if (now < L.stall_next)
			continue;
		L.stall_next = now + 60000 * MS;   /* once more every minute */
		nx2p_log(NX2P_CRASH, NX2P_K, "WATCHDOG", "WARN", "no progress for %llu s, state of all threads follows",
			 (unsigned long long)((now - beat) / 1000000000ULL));
		say_threads(NX2P_CRASH, NX2P_K, "WATCHDOG", "WARN");
		void (*f)(unsigned) = __atomic_load_n(&L.on_stall, __ATOMIC_ACQUIRE);
		if (f)
			f((unsigned)((now - beat) / 1000000000ULL));
	}
	nx2p_thread_done();
}

/* ---- open and close ---- */
struct highest { unsigned run; };
static int run_seen(const char *name, void *arg)
{
	struct highest *h = arg;
	if (strncmp(name, "run-", 4))
		return 0;
	unsigned v = 0;
	int digits = 0;
	for (const char *p = name + 4; *p >= '0' && *p <= '9'; p++, digits++)
		v = v * 10 + (unsigned)(*p - '0');
	if (digits >= 4 && v > h->run)
		h->run = v;
	return 0;
}

static uint32_t mkdirs(const char *path)
{
	char b[300];
	size_t n = strlen(path);
	if (n >= sizeof(b))
		return 0xffff;
	uint32_t e = 0;
	for (size_t i = 0; i <= n; i++) {
		if ((path[i] == '/' || !path[i]) && i && path[i - 1] != ':') {
			memcpy(b, path, i);
			b[i] = 0;
			e = plat_mkdir(b);   /* only the last one has to work */
		}
	}
	return e;
}

static void wall_text(char *out, size_t size)
{
	int64_t t = plat_wall();
	if (!t) {
		copy(out, size, "unknown");
		return;
	}
	int64_t days = t / 86400, rest = t % 86400;
	/* civil date from days since 1970 */
	int64_t z = days + 719468, era = z / 146097, doe = z - era * 146097;
	int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365, doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
	int64_t mp = (5 * doy + 2) / 153, d = doy - (153 * mp + 2) / 5 + 1, m = mp < 10 ? mp + 3 : mp - 9;
	int64_t y = yoe + era * 400 + (m <= 2);
	nx2p_snprintf(out, size, "%04d-%02d-%02dT%02d:%02d:%02dZ", (int)y, (int)m, (int)d, (int)(rest / 3600),
		      (int)(rest / 60 % 60), (int)(rest % 60));
}

static uint32_t small_file(const char *name, const char *text)
{
	char p[300];
	struct plat_file f = { 0 };
	nx2p_snprintf(p, sizeof(p), "%s/%s", L.root, name);
	uint32_t e = plat_open(&f, p);
	if (!e)
		e = plat_write(&f, 0, text, strlen(text), 1);
	plat_close(&f);
	return e;
}

static uint32_t sink_open(struct sink *s, const char *name, char *buf, char *spare, uint32_t size)
{
	char p[320], h[700], wall[32];
	nx2p_snprintf(p, sizeof(p), "%s/%s", L.dir, name);
	s->buf = buf;
	s->spare = spare;
	s->size = size;
	s->len = s->left = 0;
	s->off = 0;
	uint32_t e = plat_open(&s->f, p);
	if (e)
		return e;
	wall_text(wall, sizeof(wall));
	int n = nx2p_snprintf(h, sizeof(h),
			      "# " NX2P_NAME " %s | stage %s | run %04u | %s\n"
			      "# " NX2P_CREDIT "\n"
			      "# source of %s | started %s (console clock, UTC)\n"
			      "# [seconds since the first instruction] #line class thread phase verb text\n"
			      "# class K: on the card before the program goes on, N: written at once, M: collected up to 250 ms\n",
			      L.build, L.stage, L.run, name, NX2P_BUILD_TIME, wall);
	e = raw_write(&s->f, 0, h, (size_t)n, 1);
	if (e)
		write_failed(e);
	else
		s->off = (uint64_t)n;
	return e;
}

int nx2p_log_open(const struct nx2p_log_options *o)
{
	int got = lock_try(3000 * MS);
	if (L.open) {
		if (got == GOT)
			unlock();
		return 0;
	}
	if (o->screen)
		L.screen = o->screen;
	L.cap = o->run_cap ? o->run_cap : 256ULL << 20;
	L.unclean[0] = 0;
	copy(L.root, sizeof(L.root), o->root ? o->root : NX2P_DIAG_ROOT);
	copy(L.stage, sizeof(L.stage), o->stage ? o->stage : "?");
	copy(L.build, sizeof(L.build), NX2P_BUILD_ID);

	uint32_t e = mkdirs(L.root);
	char seq[32] = { 0 }, p[320];
	size_t n = 0;
	struct highest h = { 0 };
	nx2p_snprintf(p, sizeof(p), "%s/run.seq", L.root);
	if (!plat_read(p, 0, seq, sizeof(seq) - 1, &n))
		for (size_t i = 0; i < n && seq[i] >= '0' && seq[i] <= '9'; i++)
			h.run = h.run * 10 + (unsigned)(seq[i] - '0');
	if (!e)
		e = plat_list(L.root, run_seen, &h);   /* the folders count too, should run.seq be gone */
	L.run = h.run + 1;
	nx2p_snprintf(L.dir, sizeof(L.dir), "%s/run-%04u-%s-%s", L.root, L.run, L.stage, NX2P_COMMIT);
	if (!e)
		e = mkdirs(L.dir);

	/* did the run before end? */
	char was[300] = { 0 };
	nx2p_snprintf(p, sizeof(p), "%s/active.run", L.root);
	if (!plat_read(p, 0, was, sizeof(was) - 1, &n) && n) {
		was[strcspn(was, "\r\n")] = 0;
		copy(L.unclean, sizeof(L.unclean), was);
	}
	if (!e)
		e = sink_open(&L.master, "master.log", L.mbuf[0], L.mbuf[1], MASTER_BUF);
	uint32_t e2 = 0;
	for (int i = 0; i < NX2P_CHANNELS && !e; i++) {
		uint32_t c = sink_open(&L.ch[i], file_names[i], L.cbuf[i][0], L.cbuf[i][1], CHANNEL_BUF);
		if (c)
			e2 = c;   /* master.log still has everything */
	}
	if (e) {
		L.failed_open = 1;
		L.st.last_error = e;
		plat_close(&L.master.f);
		if (got == GOT)
			unlock();
		nx2p_log(NX2P_PREBOOT, NX2P_K, "LOG.OPEN", "FAIL", "cannot write below %s (%#x): lines only on the screen", L.root, e);
		return -1;
	}
	L.crash_off = L.ch[NX2P_CRASH].off;
	L.open = 1;

	/* what happened before the files were there */
	uint32_t early = E.early_lines;
	for (uint32_t i = 0; i + 4 <= E.early_len;) {
		const unsigned char *r = (const unsigned char *)E.early + i;
		uint32_t len = r[2] | (uint32_t)r[3] << 8;
		line_out(r[0], NX2P_M, (const char *)r + 4, len);
		i += len + 4;
	}
	L.st.early_lines = early;
	L.st.early_lost = E.early_lost;
	sink_out(&L.master, 1);
	for (int i = 0; i < NX2P_CHANNELS; i++)
		sink_out(&L.ch[i], 1);
	E.early_len = 0;
	if (got == GOT)
		unlock();

	char b[360];
	nx2p_snprintf(b, sizeof(b), "%u\n", L.run);
	uint32_t s1 = small_file("run.seq", b);
	nx2p_snprintf(b, sizeof(b), "%s\n", L.dir);
	uint32_t s2 = small_file("active.run", b);
	uint32_t s3 = small_file("LATEST.txt", b);
	nx2p_snprintf(p, sizeof(p), "%s/98_blackbox.bin", L.dir);
	uint32_t s4 = plat_open(&L.box, p);
	if (!s4) {
		/* full size from the start: later writes change no directory entry */
		static const char zero[4096];
		for (uint64_t off = 0; off < 2 * BOX_AREA && !s4; off += sizeof(zero))
			s4 = plat_write(&L.box, off, zero, sizeof(zero), off + sizeof(zero) == 2 * BOX_AREA);
	}
	nx2p_beat();
	uint32_t s5 = s4 ? s4 : plat_thread_start(0, helper, NULL);
	nx2p_log(NX2P_PREBOOT, NX2P_K, "LOG.OPEN", e2 | s1 | s2 | s3 | s4 | s5 ? "FAIL" : "OK",
		 "dir=%s early_lines=%u early_lost=%u channel=%#x seq=%#x active=%#x latest=%#x box=%#x helper=%#x", L.dir, early,
		 L.st.early_lost, e2, s1, s2, s3, s4, s5);
	if (L.unclean[0])
		nx2p_log(NX2P_PREBOOT, NX2P_K, "LOG.OPEN", "WARN", "the run before did not end properly: %s", L.unclean);
	return 0;
}

void nx2p_log_screen(void (*screen)(const char *line)) { L.screen = screen; }
int nx2p_log_is_open(void) { return L.open; }
const char *nx2p_log_dir(void) { return L.open ? L.dir : ""; }
unsigned nx2p_log_run(void) { return L.run; }
const char *nx2p_log_unclean(void) { return L.unclean; }

void nx2p_log_close(const char *why)
{
	if (!L.open)
		return;
	nx2p_watch(0);
	nx2flight_card_close();
	__atomic_store_n(&L.helper_stop, 1, __ATOMIC_RELEASE);
	plat_thread_wait(0);
	if (L.box.open) {
		box_write();
		uint32_t e = plat_flush(&L.box);
		if (e)
			write_failed(e);
		plat_close(&L.box);
	}
	if (!L.crashes)
		nx2p_log(NX2P_CRASH, NX2P_K, "LOG.CLOSE", "INFO", "no crash in this run");
	nx2p_log(NX2P_PREBOOT, NX2P_K, "LOG.CLOSE", "END", "%s | lines=%llu lost=%llu write_errors=%llu last_error=%#x flushes=%llu slowest_flush=%llu us bytes=%llu",
		 why ? why : "normal", (unsigned long long)L.st.lines + 1, (unsigned long long)L.st.lost,
		 (unsigned long long)L.st.write_errors, L.st.last_error, (unsigned long long)L.st.flushes,
		 (unsigned long long)(L.st.slowest_flush_ns / 1000), (unsigned long long)L.st.bytes);
	const int card = card_try(3000 * MS);
	int got = lock_try(3000 * MS);
	sink_out(&L.master, 1);
	int left = L.master.len || L.master.left;
	for (int i = 0; i < NX2P_CHANNELS; i++) {
		sink_out(&L.ch[i], 1);
		left |= L.ch[i].len || L.ch[i].left;
		plat_close(&L.ch[i].f);
	}
	plat_close(&L.master.f);
	L.open = 0;
	L.helper_stop = 0;
	gather = quiet = 0;
	if (got == GOT)
		unlock();
	if (card == GOT)
		card_free();
	/* only a run whose last line is on the card counts as ended */
	if (!left) {
		char p[320];
		nx2p_snprintf(p, sizeof(p), "%s/active.run", L.root);
		uint32_t e = plat_remove(p);
		if (e && L.screen)
			L.screen("LOG: active.run could not be removed");
	}
}

void nx2p_log_stats(struct nx2p_log_stats *s)
{
	int got = lock_try(100 * MS);
	*s = L.st;
	if (!L.open) {
		s->early_lines = E.early_lines;
		s->early_lost = E.early_lost;
	}
	if (got == GOT)
		unlock();
}

void nx2p_log_inject_failures(int n) { L.inject = n; }
void nx2p_log_inject_delay(int ms) { slow_ms = ms; }

size_t nx2p_log_ring(char *out, size_t size)
{
	size_t o = 0;
	if (!size)
		return 0;
	out[0] = 0;
	int got = lock_try(100 * MS);
	for (uint32_t i = 0; i < RING_LINES; i++) {
		const char *l = L.ring[(L.ring_next + i) % RING_LINES];
		size_t n = strlen(l);
		if (!n)
			continue;
		if (o + n + 2 > size)
			break;
		memcpy(out + o, l, n);
		o += n;
		out[o++] = '\n';
		out[o] = 0;
	}
	if (got == GOT)
		unlock();
	return o;
}

/* ---- crash report ----
 * Its lines go straight to 99_crash_dump.log behind what is there, past the
 * buffers and the lock, and to the screen. master.log gets the summary. */
static void crash_line(int flush, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void crash_line(int flush, const char *fmt, ...)
{
	static char b[LINE_MAX_LEN];   /* one crash at a time, see crash_owner */
	va_list ap;
	va_start(ap, fmt);
	int n = nx2p_vsnprintf(b, sizeof(b) - 1, fmt, ap);
	va_end(ap);
	if (n > (int)sizeof(b) - 2)
		n = (int)sizeof(b) - 2;
	b[n++] = '\n';
	b[n] = 0;
	struct sink *s = &L.ch[NX2P_CRASH];
	if (s->f.open) {
		uint32_t e = raw_write(&s->f, L.crash_off, b, (size_t)n, flush);
		if (e)
			write_failed(e);
		else
			L.crash_off += (uint64_t)n;
	} else if (L.screen) {
		b[n - 1] = 0;
		L.screen(b);
	}
}

static void crash_map(const char *text, void *arg)
{
	(void)arg;
	crash_line(0, "  %s", text);
}

void nx2p_crash(const char *cause, const struct nx2p_regs *r, const char *fmt, ...)
{
	uint64_t me = plat_thread_key(), none = 0;
	char detail[512], where[120], where2[120];
	va_list ap;
	va_start(ap, fmt);
	nx2p_vsnprintf(detail, sizeof(detail), fmt, ap);
	va_end(ap);
	if (!__atomic_compare_exchange_n(&L.crash_owner, &none, me, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
		if (none == me) {   /* the report itself crashed: one line, no more risks */
			crash_line(1, "!! a second crash inside the report: %s: %s", cause, detail);
			return;
		}
		for (int i = 0; i < 200 && __atomic_load_n(&L.crash_owner, __ATOMIC_ACQUIRE); i++)
			plat_sleep_ns(10 * MS);
		none = 0;
		if (!__atomic_compare_exchange_n(&L.crash_owner, &none, me, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
			return;   /* the other report never finished; the black box has this thread */
	}
	struct nx2p_regs own;
	if (!r) {
		memset(&own, 0, sizeof(own));
		own.pc = (uint64_t)(uintptr_t)__builtin_return_address(0);
		own.x[29] = (uint64_t)(uintptr_t)__builtin_frame_address(0);
		own.x[30] = own.pc;
		own.sp = own.x[29];
		r = &own;
	}
	/* lines that wait in the buffer come first */
	const int card = gather ? card_try(500 * MS) : MINE;   /* LATE: whoever has it may never let go */
	int got = lock_try(500 * MS);
	if (got != LATE) {
		sink_out(&L.master, 1);
		sink_out(&L.ch[NX2P_CRASH], 1);
		if (L.ch[NX2P_CRASH].off > L.crash_off)
			L.crash_off = L.ch[NX2P_CRASH].off;
	}
	struct slot *s = slot_find(0);
	uint64_t t = nx2p_now_ns();
	L.crashes++;
	crash_line(0, "================================================================================");
	crash_line(0, NX2P_NAME " crash report %u | %s | stage %s | run %04u", L.crashes, NX2P_BUILD_ID, L.stage, L.run);
	crash_line(0, NX2P_CREDIT);
	crash_line(0, "time    %llu.%06llu s after the first instruction", (unsigned long long)(t / 1000000000ULL),
		   (unsigned long long)(t / 1000 % 1000000));
	crash_line(0, "cause   %s", cause);
	crash_line(0, "detail  %s", detail);
	crash_line(0, "phase   %s | %s", s && s->phase[0] ? s->phase : "-", s && s->op[0] ? s->op : "-");
	plat_describe(r->pc, where, sizeof(where));
	crash_line(1, "thread  %s (key %#llx) | pc %#llx = %s", s ? s->name : "?", (unsigned long long)me,
		   (unsigned long long)r->pc, where);
	plat_describe(r->x[30], where2, sizeof(where2));
	crash_line(0, "lr      %#llx = %s", (unsigned long long)r->x[30], where2);
	crash_line(0, "fault   far=%#llx esr=%#llx pstate=%#llx desc=%#x sp=%#llx", (unsigned long long)r->far,
		   (unsigned long long)r->esr, (unsigned long long)r->pstate, r->desc, (unsigned long long)r->sp);
	for (int i = 0; i < 31; i += 4) {
		char b[120];
		int n = 0;
		for (int k = i; k < i + 4 && k < 31; k++)
			n += nx2p_snprintf(b + n, sizeof(b) - (size_t)n, "x%-2d %016llx  ", k, (unsigned long long)r->x[k]);
		crash_line(0, "%s", b);
	}
	uint64_t used, total, su, st;
	plat_memory(&used, &total, &su, &st);
	crash_line(1, "memory  %llu of %llu MiB used, system resource %llu of %llu KiB", (unsigned long long)(used >> 20),
		   (unsigned long long)(total >> 20), (unsigned long long)(su >> 10), (unsigned long long)(st >> 10));
	crash_line(0, "call chain (from the frame pointers):");
	uint64_t fp = r->x[29], last = 0;
	for (int i = 0; i < 48 && fp && !(fp & 7) && fp > last && plat_readable(fp, 16); i++) {
		uint64_t f[2];
		memcpy(f, (const void *)(uintptr_t)fp, sizeof(f));
		if (!f[1])
			break;
		plat_describe(f[1], where2, sizeof(where2));
		crash_line(0, "  #%-2d %016llx  %s", i, (unsigned long long)f[1], where2);
		last = fp;
		fp = f[0];
	}
	crash_line(0, "threads:");
	uint32_t n = __atomic_load_n(&slot_count, __ATOMIC_ACQUIRE);
	for (uint32_t i = 0; i < n && i < SLOTS; i++) {
		struct slot c = slots[i];
		if (c.key)
			crash_line(0, "  %-3u %-11s %-24s %s (since %llu ms, %u calls, last %u)", i, c.name, c.phase, c.op,
				   (unsigned long long)(t > c.since ? (t - c.since) / MS : 0), c.calls, c.nr);
	}
	crash_line(1, "last lines of the log:");
	for (uint32_t i = 0; i < 200 && i < RING_LINES; i++) {
		const char *l = L.ring[(L.ring_next + RING_LINES - 200 + i) % RING_LINES];
		if (l[0])
			crash_line(0, "  %s", l);
	}
	crash_line(0, "last events (calls, images, memory):");
	nx2flight_dump(64, crash_map, NULL);
	crash_line(0, "memory map:");
	plat_maps(crash_map, NULL);
	crash_line(1, "================================ end of report %u ================================", L.crashes);
	L.ch[NX2P_CRASH].off = L.crash_off;
	/* the summary, with a number like every other line */
	char text[700];
	nx2p_snprintf(text, sizeof(text), "%s: %s | pc=%#llx (%s) lr=%#llx far=%#llx esr=%#llx | see 99_crash_dump.log", cause, detail,
		      (unsigned long long)r->pc, where, (unsigned long long)r->x[30], (unsigned long long)r->far,
		      (unsigned long long)r->esr);
	one_line(-1, NX2P_K, t, s ? s->name : "?", s && s->phase[0] ? s->phase : "CRASH", "CRASH", text);
	if (gather && L.open)
		sink_out(&L.master, 1);
	if (got == GOT)
		unlock();
	if (card == GOT)
		card_free();
	__atomic_store_n(&L.crash_owner, 0, __ATOMIC_RELEASE);
}
