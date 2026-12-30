/* SPDX-License-Identifier: GPL-2.0-or-later
 * Project maintainer: EreCore (Dean Schroeder) */
#include "nx2flight.h"
#include "nx2p_log.h"
#include "nx2p_plat.h"
#include <stdlib.h>

#define RING 65536u              /* 1.5 MB, half a second of a very busy system */
#define FILE_EVENTS (2u << 20)   /* 48 MiB */
#define BATCH 4096u

struct event { uint64_t ns, arg; uint32_t number; uint16_t tid; uint8_t type, zero; };
_Static_assert(sizeof(struct event) == 24, "tools/flight.py reads 24 bytes per event");
static struct event ring[RING], batch[BATCH];
static uint32_t next;
int nx2flight_verbose;

static struct {
	struct plat_file f;
	int running, stop;
	uint32_t first, done;           /* the first event of the file, the first one not in it */
	uint64_t lost, errors;
	uint32_t last_error;
} card;

void nx2flight(int type, int tid, uint64_t arg)
{
	uint32_t n = __atomic_fetch_add(&next, 1, __ATOMIC_RELAXED);
	struct event *e = &ring[n % RING];
	__atomic_store_n(&e->number, 0, __ATOMIC_RELAXED);   /* being written */
	__atomic_thread_fence(__ATOMIC_RELEASE);
	__atomic_store_n(&e->ns, nx2p_now_ns(), __ATOMIC_RELAXED);
	__atomic_store_n(&e->arg, arg, __ATOMIC_RELAXED);
	__atomic_store_n(&e->tid, (uint16_t)tid, __ATOMIC_RELAXED);
	__atomic_store_n(&e->type, (uint8_t)type, __ATOMIC_RELAXED);
	__atomic_store_n(&e->number, n + 1, __ATOMIC_RELEASE);
}

void nx2flight_trace(int on)
{
	__atomic_store_n(&nx2flight_verbose, on, __ATOMIC_RELEASE);
	nx2p_log(NX2P_RUNTIME, NX2P_K, "FLIGHT", "INFO", "every system call is recorded: %s", on ? "yes" : "no");
}

/* 1: the event is in to; 0: a thread is writing it this moment, or it was overwritten */
static int take(struct event *to, uint32_t n)
{
	const struct event *e = &ring[n % RING];
	if (__atomic_load_n(&e->number, __ATOMIC_ACQUIRE) != n + 1)
		return 0;
	*to = (struct event){ .ns = __atomic_load_n(&e->ns, __ATOMIC_RELAXED), .arg = __atomic_load_n(&e->arg, __ATOMIC_RELAXED),
			      .tid = __atomic_load_n(&e->tid, __ATOMIC_RELAXED), .type = __atomic_load_n(&e->type, __ATOMIC_RELAXED),
			      .number = n + 1 };
	__atomic_thread_fence(__ATOMIC_ACQUIRE);
	return __atomic_load_n(&e->number, __ATOMIC_RELAXED) == n + 1;
}

static void writer(void *arg)
{
	(void)arg;
	nx2p_thread_name("flight");
	uint32_t k = card.first;
	int tries = 0;
	for (;;) {
		const int stop = __atomic_load_n(&card.stop, __ATOMIC_ACQUIRE);
		const uint32_t end = __atomic_load_n(&next, __ATOMIC_ACQUIRE);
		if (end - k > RING) {            /* too many for the card */
			card.lost += end - k - RING / 2;
			k = end - RING / 2;
		}
		uint32_t at = (k - card.first) % FILE_EVENTS, most = FILE_EVENTS - at, n = 0;
		if (most > BATCH)
			most = BATCH;
		while (n < most && k + n != end && take(&batch[n], k + n))
			n++;
		if (!n && k != end && ++tries > 200) {
			/* its thread does not come back to it: an empty event */
			batch[0] = (struct event){ .number = k + 1 };
			card.lost++;
			n = 1;
		}
		if (n) {
			tries = 0;
			uint32_t e = plat_write(&card.f, (uint64_t)at * sizeof(batch[0]), batch, n * sizeof(batch[0]), 0);
			if (e) {
				card.last_error = e;
				if (!card.errors++)
					nx2p_log(NX2P_CRASH, NX2P_K, "FLIGHT", "ERROR", "05_flight.bin: writing failed (%#x)", e);
			}
			k += n;
		} else if (stop) {
			break;
		}
		/* On Switch 2 batch at 20-100 ms (10-50 Hz) to avoid SD bus contention
		 * during games; on host/tests keep fast 0.5-10 ms cadence. */
		const uint32_t pending = __atomic_load_n(&next, __ATOMIC_RELAXED) - k;
#ifdef NX2_SWITCH2
		plat_sleep_ns(nx2flight_verbose ? 1000000ULL : pending >= 2048u ? 20000000ULL : 100000000ULL);
#else
		plat_sleep_ns(pending >= 512u ? 500000ULL : 10000000ULL);
#endif
	}
	card.done = k;
	nx2p_thread_done();
}

int nx2flight_card(const char *dir)
{
	char p[320];
	if (card.running)
		return 0;
	const char *all = getenv("NX2_FLIGHT_ALL");
	nx2flight_verbose = all && all[0] && all[0] != '0';
	nx2p_snprintf(p, sizeof(p), "%s/05_flight.bin", dir);
	uint32_t e = plat_open(&card.f, p);
	if (!e) {
		uint32_t end = __atomic_load_n(&next, __ATOMIC_ACQUIRE);
		card.first = card.done = end > RING / 2 ? end - RING / 2 : 0;
		card.stop = 0;
		card.lost = card.errors = 0;
		e = plat_thread_start(1, writer, NULL);
		if (e)
			plat_close(&card.f);
	}
	card.running = !e;
	if (e)
		nx2p_log(NX2P_CRASH, NX2P_K, "FLIGHT", "ERROR", "%s: %#x, a crash will tell less", p, e);
	else
		nx2p_log(NX2P_RUNTIME, NX2P_K, "FLIGHT", "INFO", "every event goes to 05_flight.bin, from number %u on", card.first + 1);
	return e ? -1 : 0;
}

void nx2flight_card_close(void)
{
	if (!card.running)
		return;
	__atomic_store_n(&card.stop, 1, __ATOMIC_RELEASE);
	plat_thread_wait(1);
	uint32_t e = plat_flush(&card.f);
	plat_close(&card.f);
	card.running = 0;
	nx2p_log(NX2P_RUNTIME, NX2P_K, "FLIGHT", e || card.errors ? "ERROR" : "RESULT", "flight.events=%u lost=%llu errors=%llu last_error=%#x",
		 card.done - card.first, (unsigned long long)card.lost, (unsigned long long)card.errors, e ? e : card.last_error);
}

void nx2flight_dump(int n, void (*line)(const char *text, void *arg), void *arg)
{
	static const char *const names[NX2F_KINDS] = {
		"?", "call", "return", "run", "park", "map", "mapped", "unmap", "unmapped", "protect", "protected", "op", "disk",
		"disk-done", "thread", "frame", "data", "data-free", "note", "vm-pc", "vm-addr", "vm-len", "vm-arg", "from",
		"ioctl", "gl", "name", "named",
	};
	uint32_t end = __atomic_load_n(&next, __ATOMIC_ACQUIRE);
	uint32_t have = end < RING ? end : RING, want = (uint32_t)n < have ? (uint32_t)n : have;
	for (uint32_t k = end - want; k != end; k++) {
		uint32_t i = k % RING;
		char b[120];
		if (__atomic_load_n(&ring[i].number, __ATOMIC_ACQUIRE) != k + 1)
			continue;
		nx2p_snprintf(b, sizeof(b), "%llu.%06llu %-9s tid=%u %#llx", (unsigned long long)(ring[i].ns / 1000000000ULL),
			      (unsigned long long)(ring[i].ns / 1000 % 1000000), ring[i].type < NX2F_KINDS ? names[ring[i].type] : "?",
			      ring[i].tid, (unsigned long long)ring[i].arg);
		line(b, arg);
	}
}
