/* SPDX-License-Identifier: GPL-2.0-or-later
 * Memory that goes away while the kernel copies into it, and memory that
 * stays: the first may give EFAULT, the second never, nothing ends.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

enum { LEN = 256 << 10 };
static char *moving;
static volatile int stop;
static long good, refused, odd, changes, steady_bad;

static void *into_moving(void *arg)
{
	int fd = open(arg ? "/dev/zero" : "/dev/urandom", O_RDONLY);
	while (!stop) {
		long r = read(fd, moving, LEN);
		if (r > 0)
			__atomic_fetch_add(&good, 1, __ATOMIC_RELAXED);
		else if (r < 0 && errno == EFAULT)
			__atomic_fetch_add(&refused, 1, __ATOMIC_RELAXED);
		else
			__atomic_fetch_add(&odd, 1, __ATOMIC_RELAXED);
	}
	close(fd);
	return NULL;
}

/* its own memory, whose neighbours change all the time */
static void *steady(void *arg)
{
	int fd = open("/dev/zero", O_RDONLY);
	char *b = mmap(NULL, 3 * 65536, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	(void)arg;
	for (int i = 0; !stop; i++) {
		if (read(fd, b + 65536, 65536) != 65536)
			__atomic_fetch_add(&steady_bad, 1, __ATOMIC_RELAXED);
		mprotect(b, 65536, i & 1 ? PROT_READ : PROT_READ | PROT_WRITE);
		mprotect(b + 2 * 65536, 65536, i & 1 ? PROT_NONE : PROT_READ | PROT_WRITE);
	}
	close(fd);
	return NULL;
}

int main(int argc, char **argv)
{
	int seconds = argc > 1 ? atoi(argv[1]) : 5;
	pthread_t t[4];
	moving = mmap(NULL, LEN, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	for (int i = 0; i < 4; i++)
		pthread_create(&t[i], NULL, i < 2 ? into_moving : steady, i ? moving : NULL);
	struct timespec a, b;
	clock_gettime(CLOCK_MONOTONIC, &a);
	do {
		/* takes rights, contents and the whole range away and gives them back */
		switch (changes++ % 3) {
		case 0:
			mprotect(moving, LEN, PROT_NONE);
			mprotect(moving, LEN, PROT_READ | PROT_WRITE);
			break;
		case 1:
			madvise(moving, LEN, MADV_DONTNEED);
			break;
		default:
			if (mmap(moving, LEN, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) != moving)
				odd++;
		}
		clock_gettime(CLOCK_MONOTONIC, &b);
	} while (b.tv_sec - a.tv_sec < seconds);
	stop = 1;
	for (int i = 0; i < 4; i++)
		pthread_join(t[i], NULL);
	printf("%ld changes, %ld read, %ld refused, %ld odd, %ld good buffers refused\n", changes, good, refused, odd, steady_bad);
	return steady_bad || odd || !good ? 1 : 0;
}
