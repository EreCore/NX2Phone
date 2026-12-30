/* SPDX-License-Identifier: GPL-2.0-or-later
 * Guest test for low-4GiB memory: ART allocation patterns, fork isolation,
 * concurrent two-process collision avoidance, and orphan-fork cleanup (WP23 5c).
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif

#define LOW_LIMIT (1ULL << 32)
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "guest line %d (errno=%d): %s\n", __LINE__, errno, #x); return 1; } } while (0)

/* A thread keeps writing to the first and the last page of an area while the
 * pages between them are unmapped one by one. They share one piece of memory on
 * the host, and it must not go away for a moment: that would end the game. */
static atomic_int stop;

static void *neighbour(void *area)
{
	atomic_ullong *w[2] = { area, (atomic_ullong *)((char *)area + (1ULL << 20) - 4096) };
	unsigned long long n = 0;
	for (; !atomic_load_explicit(&stop, memory_order_relaxed); n++)
		for (int i = 0; i < 2; i++)
			if (atomic_fetch_add_explicit(w[i], 1, memory_order_relaxed) != n)
				return (void *)1;
	return NULL;
}

static int run_neighbour(void)
{
	for (int round = 0; round < 12; round++) {
		char *area = mmap((void *)0x10000000ULL, 1ULL << 20, PROT_READ | PROT_WRITE,
				  MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		CHECK(area != MAP_FAILED && (uintptr_t)area + (1ULL << 20) <= LOW_LIMIT);
		pthread_t t;
		void *bad = NULL;
		atomic_store(&stop, 0);
		CHECK(!pthread_create(&t, NULL, neighbour, area));
		for (uint64_t at = 4096; at < (1ULL << 20) - 4096; at += 4096)
			CHECK(!munmap(area + at, 4096));
		/* Who gets the addresses next finds zeroes there. */
		char *again = mmap(area + 65536, 65536, PROT_READ | PROT_WRITE,
				   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
		CHECK(again == area + 65536);
		for (int i = 0; i < 65536; i++)
			CHECK(!again[i]);
		memset(again, 0x77, 65536);
		CHECK(!munmap(again, 65536));
		atomic_store(&stop, 1);
		CHECK(!pthread_join(t, &bad) && !bad);
		CHECK(!munmap(area, 4096) && !munmap(area + (1ULL << 20) - 4096, 4096));
	}
	return 0;
}

static int run_worker(int rd, int wr)
{
	/* Parent holds 0x2000000..0x6000000 right now. */
	void *col = mmap((void *)0x2000000ULL, 0x1000000ULL, PROT_READ | PROT_WRITE,
			 MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
	CHECK(col == MAP_FAILED && errno == EEXIST);

	void *alt = mmap((void *)0x2000000ULL, 0x400000ULL, PROT_READ | PROT_WRITE,
			 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	CHECK(alt != MAP_FAILED);
	uintptr_t a = (uintptr_t)alt;
	CHECK(a + 0x400000ULL <= LOW_LIMIT);
	CHECK(a >= 0x6000000ULL || a + 0x400000ULL <= 0x2000000ULL);
	memset(alt, 0x3c, 0x400000ULL);

	/* Signal parent that we hold live low-4GiB memory concurrently. */
	char ok = 'K';
	CHECK(write(wr, &ok, 1) == 1);
	char go = 0;
	CHECK(read(rd, &go, 1) == 1 && go == 'G');

	/* Ensure parent did not clobber our memory. */
	for (size_t i = 0; i < 0x400000ULL; i += 4096)
		CHECK(((unsigned char *)alt)[i] == 0x3c);
	CHECK(munmap(alt, 0x400000ULL) == 0);
	return 0;
}

static int run_orphan(void)
{
	int p[2];
	CHECK(pipe(p) == 0);
	void *m = mmap((void *)0x30000000ULL, 2ULL << 20, PROT_READ | PROT_WRITE,
		       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	CHECK(m != MAP_FAILED && (uintptr_t)m + (2ULL << 20) <= LOW_LIMIT);
	*(volatile uint64_t *)m = 0x55aa55aa11223344ULL;

	pid_t c = fork();
	CHECK(c >= 0);
	if (c == 0) {
		close(p[1]);
		char b;
		while (read(p[0], &b, 1) > 0)
			;
		close(p[0]);
		if (*(volatile uint64_t *)m != 0x55aa55aa11223344ULL)
			_exit(11);
		*(volatile uint64_t *)m = 0x9988776655443322ULL;
		void *extra = mmap((void *)0x32000000ULL, 1ULL << 20, PROT_READ | PROT_WRITE,
				   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		if (extra == MAP_FAILED || (uintptr_t)extra + (1ULL << 20) > LOW_LIMIT)
			_exit(12);
		memset(extra, 0x77, 1ULL << 20);
		_exit(0);
	}
	close(p[0]);
	/* Parent exits immediately while child still uses low-4GiB memory. */
	return 0;
}

int main(int argc, char **argv)
{
	if (argc == 4 && !strcmp(argv[1], "worker"))
		return run_worker(atoi(argv[2]), atoi(argv[3]));
	if (argc == 2 && !strcmp(argv[1], "orphan"))
		return run_orphan();
	if (argc == 2 && !strcmp(argv[1], "neighbour"))
		return run_neighbour();

	/* 0. /proc/self/stat field 28 (startstack) must match [stack] in /proc/self/maps (needed by bionic). */
	{
		FILE *sf = fopen("/proc/self/stat", "r");
		CHECK(sf != NULL);
		char line[1024];
		CHECK(fgets(line, sizeof(line), sf) != NULL);
		fclose(sf);
		char *rp = strrchr(line, ')');
		CHECK(rp != NULL);
		unsigned long long startstack = 0;
		CHECK(sscanf(rp + 1,
			     " %*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %*u %*u"
			     " %*d %*d %*d %*d %*d %*d %*u %*u %*d %*u %*u %*u %llu",
			     &startstack) == 1);
		CHECK(startstack != 0);
		FILE *mf = fopen("/proc/self/maps", "r");
		CHECK(mf != NULL);
		int found = 0;
		while (fgets(line, sizeof(line), mf)) {
			unsigned long long lo = 0, hi = 0;
			if (sscanf(line, "%llx-%llx", &lo, &hi) == 2 &&
			    lo <= startstack && startstack <= hi) {
				found = 1;
				break;
			}
		}
		fclose(mf);
		CHECK(found);
	}

	/* 1. Exact ART heap call: mmap(0x2000000, 0x4000000, RW, MAP_PRIVATE|MAP_ANONYMOUS|MAP_FIXED_NOREPLACE) */
	void *heap = mmap((void *)0x2000000ULL, 0x4000000ULL, PROT_READ | PROT_WRITE,
			  MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
	CHECK(heap == (void *)0x2000000ULL);
	volatile uint64_t *hp = (volatile uint64_t *)heap;
	CHECK(hp[0] == 0 && hp[1024] == 0);
	hp[0] = 0xcafebabe00000001ULL;
	hp[512] = 0xcafebabe00000002ULL;

	/* msync on mapped low memory succeeds, unmapped low memory returns ENOMEM. */
	CHECK(msync(heap, 4096, MS_SYNC) == 0);
	errno = 0;
	CHECK(msync((void *)0x12000000ULL, 4096, MS_SYNC) == -1 && errno == ENOMEM);

	/* MADV_DONTNEED zeroes only the requested page. */
	CHECK(madvise(heap, 4096, MADV_DONTNEED) == 0);
	CHECK(hp[0] == 0 && hp[512] == 0xcafebabe00000002ULL);
	hp[0] = 0x1111222233334444ULL;

	/* 2. PROT_NONE reservation (boot image pattern) + RO page for fork isolation. */
	void *resv = mmap((void *)0x70e5c000ULL, 16ULL << 20, PROT_NONE,
			  MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
	CHECK(resv == (void *)0x70e5c000ULL);
	CHECK(mprotect(resv, 4096, PROT_READ | PROT_WRITE) == 0);
	volatile uint64_t *rp = (volatile uint64_t *)resv;
	rp[0] = 0xabcdef0123456789ULL;
	CHECK(mprotect(resv, 4096, PROT_READ) == 0);
	CHECK(rp[0] == 0xabcdef0123456789ULL);

	/* 3. Fork isolation on RW, RO, and PROT_NONE low-4GiB mappings. */
	pid_t c = fork();
	CHECK(c >= 0);
	if (c == 0) {
		if (hp[0] != 0x1111222233334444ULL || rp[0] != 0xabcdef0123456789ULL)
			_exit(21);
		hp[0] = 0x9999999999999999ULL;
		/* Child commits part of parent's PROT_NONE tail and writes it. */
		char *tail = (char *)resv + 4096;
		if (mprotect(tail, 8192, PROT_READ | PROT_WRITE) != 0)
			_exit(22);
		memset(tail, 0xee, 8192);
		/* Child decommits parent's page 1 of heap. */
		if (mprotect((char *)heap + 4096, 4096, PROT_NONE) != 0)
			_exit(23);
		/* Child allocates its own low-4GiB region and exits without unmapping. */
		void *own = mmap((void *)0x2000000ULL, 1ULL << 20, PROT_READ | PROT_WRITE,
				 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		if (own == MAP_FAILED || (uintptr_t)own + (1ULL << 20) > LOW_LIMIT)
			_exit(24);
		memset(own, 0xaa, 1ULL << 20);
		_exit(0);
	}
	int st = 0;
	CHECK(waitpid(c, &st, 0) == c && WIFEXITED(st) && WEXITSTATUS(st) == 0);
	/* Parent must see its original RW and RO contents completely restored! */
	CHECK(hp[0] == 0x1111222233334444ULL);
	CHECK(hp[512] == 0xcafebabe00000002ULL);
	CHECK(rp[0] == 0xabcdef0123456789ULL);

	/* 4. Concurrent sibling process via fork + exec while parent holds 0x2000000. */
	int p2c[2], c2p[2];
	CHECK(pipe(p2c) == 0 && pipe(c2p) == 0);
	pid_t w = fork();
	CHECK(w >= 0);
	if (w == 0) {
		close(p2c[1]);
		close(c2p[0]);
		char rd_s[16], wr_s[16];
		snprintf(rd_s, sizeof(rd_s), "%d", p2c[0]);
		snprintf(wr_s, sizeof(wr_s), "%d", c2p[1]);
		execl(argv[0], argv[0], "worker", rd_s, wr_s, NULL);
		_exit(31);
	}
	close(p2c[0]);
	close(c2p[1]);
	char ack = 0;
	CHECK(read(c2p[0], &ack, 1) == 1 && ack == 'K');
	/* Both processes are alive simultaneously with distinct low-4GiB allocations. */
	CHECK(hp[0] == 0x1111222233334444ULL);
	char go = 'G';
	CHECK(write(p2c[1], &go, 1) == 1);
	close(p2c[1]);
	close(c2p[0]);
	CHECK(waitpid(w, &st, 0) == w && WIFEXITED(st) && WEXITSTATUS(st) == 0);

	CHECK(munmap(resv, 16ULL << 20) == 0);
	CHECK(munmap(heap, 0x4000000ULL) == 0);
	return 0;
}
