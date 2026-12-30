/* SPDX-License-Identifier: GPL-2.0-or-later
 * The flight recorder's file: nothing torn, nothing twice, in order.
 * Project maintainer: EreCore (Dean Schroeder) */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "nx2flight.h"
#include "nx2p_log.h"

#define THREADS 4
#define EACH 60000
struct event { uint64_t ns, arg; uint32_t number; uint16_t tid; uint8_t type, zero; };
#define CHECK(c) do { if (!(c)) { printf("line %d: %s\n", __LINE__, #c); exit(1); } } while (0)

static void *busy(void *p)
{
	uint64_t me = (uint64_t)(uintptr_t)p;
	for (uint64_t i = 0; i < EACH; i++) {
		nx2flight(NX2F_OP, (int)me + 1, me << 32 | i);
		if (i % 500 == 499)
			nanosleep(&(struct timespec){ .tv_nsec = 1000000 }, NULL);
	}
	return NULL;
}

int main(int n, char **v)
{
	static char path[600];
	CHECK(n == 2);
	(void)mkdir(v[1], 0755);
	const struct nx2p_log_options o = { .root = v[1], .stage = "FL" };
	CHECK(!nx2p_log_open(&o));
	nx2flight(NX2F_THREAD, 99, 7);          /* before the file: must be in it too */
	CHECK(!nx2flight_card(nx2p_log_dir()));
	snprintf(path, sizeof(path), "%s/05_flight.bin", nx2p_log_dir());
	pthread_t t[THREADS];
	for (int i = 0; i < THREADS; i++)
		CHECK(!pthread_create(&t[i], NULL, busy, (void *)(uintptr_t)i));
	for (int i = 0; i < THREADS; i++)
		pthread_join(t[i], NULL);
	nx2p_log_close("test");
	FILE *f = fopen(path, "rb");
	CHECK(f);
	struct event e;
	uint64_t have = 0, empty = 0, first = 0, seen[THREADS] = { 0 };
	uint32_t last = 0;
	while (fread(&e, sizeof(e), 1, f) == 1) {
		CHECK(e.number > last);
		last = e.number;
		have++;
		empty += !e.type;
		first += e.type == NX2F_THREAD && e.tid == 99 && e.arg == 7;
		if (e.type != NX2F_OP)
			continue;
		uint64_t who = e.arg >> 32, i = e.arg & 0xffffffff;
		CHECK(who < THREADS && e.tid == who + 1 && i < EACH && i + 1 > seen[who]);
		seen[who] = i + 1;
	}
	fclose(f);
	printf("%llu events, %llu empty, %u the last number\n", (unsigned long long)have, (unsigned long long)empty, last);
	CHECK(first == 1 && last >= THREADS * EACH && have > THREADS * EACH / 2);
	return 0;
}
