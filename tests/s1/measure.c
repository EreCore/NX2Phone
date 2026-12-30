/* SPDX-License-Identifier: GPL-2.0-or-later
 * What our kernel costs on the real console: starts of processes, waiting
 * threads, calls. Lines "VALUE <name> <number> <unit>" become measurements.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/futex.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

enum { STARTS = 100, THREADS = 1000 };

static uint64_t now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}

static int less(const void *a, const void *b)
{
	uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
	return (x > y) - (x < y);
}

static int starts(void)
{
	static uint64_t ns[STARTS];
	volatile int bad = 0;   /* vfork */
	for (int i = 0; i < STARTS; i++) {
		int st = 0;
		uint64_t t = now();
		pid_t p = vfork();
		if (!p) {
			execl("/usr/bin/s1_measure", "s1_measure", "nothing", (char *)NULL);
			_exit(9);
		}
		bad += p < 0 || waitpid(p, &st, 0) != p || st;
		ns[i] = now() - t;
	}
	qsort(ns, STARTS, sizeof(ns[0]), less);
	printf("VALUE s1.exec_ns_p50 %llu ns\nVALUE s1.exec_ns_p99 %llu ns\nVALUE s1.exec_failed %d\n", (unsigned long long)ns[STARTS / 2],
	       (unsigned long long)ns[STARTS * 99 / 100], bad);
	return bad;
}

static uint32_t gate;
static int arrived;
static void *waiter(void *arg)
{
	(void)arg;
	__atomic_fetch_add(&arrived, 1, __ATOMIC_ACQ_REL);
	while (!__atomic_load_n(&gate, __ATOMIC_ACQUIRE))
		syscall(SYS_futex, &gate, FUTEX_WAIT_PRIVATE, 0, NULL);
	return NULL;
}

/* As many threads as the phone system has: nearly all of them wait. */
static int threads(void)
{
	static pthread_t t[THREADS];
	pthread_attr_t a;
	int n = 0, e = 0;
	pthread_attr_init(&a);
	if (pthread_attr_setstacksize(&a, 131072))   /* less is refused, and then it would be 8 MiB each */
		return 1;
	uint64_t t0 = now();
	while (n < THREADS && !(e = pthread_create(&t[n], &a, waiter, NULL)))
		n++;
	uint64_t made = now() - t0;
	for (int i = 0; i < 2000 && __atomic_load_n(&arrived, __ATOMIC_ACQUIRE) < n; i++)
		usleep(5000);
	int there = __atomic_load_n(&arrived, __ATOMIC_ACQUIRE);
	usleep(300000);   /* the host's look at its threads falls into this pause */
	__atomic_store_n(&gate, 1, __ATOMIC_RELEASE);
	syscall(SYS_futex, &gate, FUTEX_WAKE_PRIVATE, 1 << 30);
	for (int i = 0; i < n; i++)
		pthread_join(t[i], NULL);
	printf("VALUE s1.threads_made %d\nVALUE s1.threads_waiting %d\nVALUE s1.thread_create_ns %llu ns\n", n, there,
	       n ? (unsigned long long)(made / (unsigned)n) : 0ULL);
	if (e)
		printf("thread %d: %s\n", n + 1, strerror(e));
	return n < THREADS || there < n;
}

static void calls(void)
{
	static char b[65536];
	const struct { const char *name; size_t n; int rounds; } reads[] = { { "1", 1, 20000 }, { "4k", 4096, 20000 }, { "64k", 65536, 3000 } };
	uint64_t t = now();
	for (int i = 0; i < 50000; i++)
		syscall(SYS_getppid);
	printf("VALUE s1.getppid_ns %llu ns\n", (unsigned long long)((now() - t) / 50000));
	int fd = open("/dev/zero", O_RDONLY);
	for (size_t k = 0; k < sizeof(reads) / sizeof(reads[0]); k++) {
		t = now();
		for (int i = 0; i < reads[k].rounds; i++)
			if (read(fd, b, reads[k].n) != (ssize_t)reads[k].n)
				return;
		printf("VALUE s1.read_%s_ns %llu ns\n", reads[k].name, (unsigned long long)((now() - t) / (unsigned)reads[k].rounds));
	}
	close(fd);
	t = now();
	for (int i = 0; i < 2000; i++) {
		char *m = mmap(NULL, 65536, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		if (m == MAP_FAILED)
			return;
		m[0] = 1;
		munmap(m, 65536);
	}
	printf("VALUE s1.mmap_64k_ns %llu ns\n", (unsigned long long)((now() - t) / 2000));
}

int main(int argc, char **argv)
{
	if (argc > 1 && !strcmp(argv[1], "nothing"))
		return 0;
	setvbuf(stdout, NULL, _IOLBF, 0);
	int bad = starts();
	calls();
	bad += threads();
	return bad ? 1 : 0;
}
