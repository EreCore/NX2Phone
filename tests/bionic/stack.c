/* SPDX-License-Identifier: GPL-2.0-or-later
 * Threads that give back their own stack and then exit, as bionic ends every
 * detached thread. SurfaceFlinger fell over it as soon as one did.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/futex.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#define SIZE (1016UL * 1024)	/* what bionic gives a thread */
#define ROUNDS 400

struct job { char *base; volatile int ran; };

/* no C library from here on: the parent's thread pointer is ours too */
static int leave(void *arg)
{
	struct job *j = arg;
	j->ran = 1;
	register long x0 __asm__("x0") = (long)j->base;
	register long x1 __asm__("x1") = (long)SIZE;
	register long x8 __asm__("x8") = SYS_munmap;
	__asm__ volatile("svc #0\n\tmov x0, #0\n\tmov x8, #93\n\tsvc #0" : "+r"(x0), "+r"(x8) : "r"(x1) : "memory");
	__builtin_unreachable();
}

int main(void)
{
	const int flags = CLONE_VM | CLONE_FS | CLONE_FILES | CLONE_SIGHAND | CLONE_THREAD | CLONE_SYSVSEM | CLONE_CHILD_CLEARTID | CLONE_PARENT_SETTID;
	int bad = 0, late = 0, p[2];
	if (pipe2(p, O_NONBLOCK)) {
		printf("ERROR pipe2 %s\n", strerror(errno));
		return 1;
	}
	for (int i = 0; i < ROUNDS && !bad; i++) {
		struct job j = { mmap(NULL, SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0), 0 };
		static volatile int tid;
		if (j.base == MAP_FAILED) {
			printf("ERROR round %d: mmap %s\n", i, strerror(errno));
			return 1;
		}
		memset(j.base, 0x5A, SIZE);
		if (clone(leave, j.base + SIZE, flags, &j, &tid, NULL, &tid) < 0) {
			printf("ERROR round %d: clone %s\n", i, strerror(errno));
			return 1;
		}
		for (int v; (v = tid) != 0;)
			syscall(SYS_futex, &tid, FUTEX_WAIT, v, NULL, NULL, 0);
		bad |= !j.ran;
		/* The memory is gone, at the latest a moment after the end: the kernel
		 * refuses to read from there. Asking for the same address again would
		 * be stricter than the console, where the host chooses addresses. */
		int gone = 0;
		for (int n = 0; n < 1000 && !gone; n++) {
			gone = write(p[1], j.base, 1) == -1 && errno == EFAULT && write(p[1], j.base + SIZE - 1, 1) == -1 && errno == EFAULT;
			if (gone)
				break;
			char drop[2];
			while (read(p[0], drop, sizeof(drop)) > 0)
				;
			late++;
			nanosleep(&(struct timespec){ 0, 1000000 }, NULL);
		}
		if (!gone) {
			printf("ERROR round %d: the stack is still there\n", i);
			bad = 1;
		}
	}
	/* a stack that is not one's own goes at once */
	char *other = mmap(NULL, SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (other == MAP_FAILED || munmap(other, SIZE) || write(p[1], other, 1) != -1 || errno != EFAULT) {
		printf("ERROR an area of somebody else\n");
		bad = 1;
	}
	printf("%d threads, waited shortly %d times, %s\n", ROUNDS, late, bad ? "wrong" : "in order");
	return bad;
}
