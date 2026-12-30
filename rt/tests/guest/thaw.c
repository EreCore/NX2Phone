/* SPDX-License-Identifier: GPL-2.0-or-later
 * Thawing a cgroup wakes every thread in it, whether it waits in the kernel or
 * not (cgroup_freeze_task). Here most are not in the kernel but compute, and
 * one that was woken there got the kernel's only processor without knowing:
 * nobody could do a system call any more. The phone stood still so after five
 * minutes, when Android ended an app (26 December). And a frozen program stands
 * still: its calls neither return nor fail, not even that for a new thread. */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

enum { WORKERS = 3, SECONDS = 4 };

static volatile unsigned turns[WORKERS];

static double now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}

static void *work(void *arg)
{
	int i = (int)(intptr_t)arg;
	for (unsigned long x = 1 + i;; turns[i]++) {
		for (int k = 0; k < 9000 + 5000 * i; k++)
			x = x * 6364136223846793005UL + 1442695040888963407UL;
		if (x == 1)
			return NULL;
		syscall(SYS_getppid);
	}
}

static void *nothing(void *arg) { return arg; }

/* in the group: computes, and says how far it is whenever it is asked */
static int child(void)
{
	pthread_t t;
	char c;
	ssize_t n;
	for (int i = 0; i < WORKERS; i++)
		if (pthread_create(&t, NULL, work, (void *)(intptr_t)i))
			return 9;
	while ((n = read(0, &c, 1)) == 1)
		if (pthread_create(&t, NULL, nothing, NULL) || pthread_join(t, NULL) ||
		    write(1, (const void *)turns, sizeof(turns)) != sizeof(turns))
			return 9;
	if (n)
		fprintf(stderr, "the child's read: %zd, errno %d\n", n, errno);
	return n ? 10 : 0;
}

static int put(const char *path, const char *what)
{
	int fd = open(path, O_WRONLY);
	if (fd < 0)
		return -1;
	ssize_t n = write(fd, what, strlen(what));
	close(fd);
	return n == (ssize_t)strlen(what) ? 0 : -1;
}

/* Does cgroup.events say so within two seconds? */
static int frozen(int want)
{
	char b[128];
	for (int i = 0; i < 200; i++) {
		int fd = open("/tmp/cg/a/cgroup.events", O_RDONLY);
		ssize_t n = read(fd, b, sizeof(b) - 1);
		close(fd);
		b[n > 0 ? n : 0] = 0;
		if (strstr(b, want ? "frozen 1" : "frozen 0"))
			return 1;
		usleep(10000);
	}
	return 0;
}

int main(int argc, char **argv)
{
	int ask[2], answer[2], bad = 0;
	unsigned before[WORKERS], after[WORKERS], thaws = 0;
	if (argc > 1 && !strcmp(argv[1], "child"))
		return child();
	if ((mkdir("/tmp/cg", 0755) && errno != EEXIST) || mount("none", "/tmp/cg", "cgroup2", 0, NULL) ||
	    (mkdir("/tmp/cg/a", 0755) && errno != EEXIST) || pipe(ask) || pipe(answer)) {
		perror("cgroup2");
		return 1;
	}
	pid_t pid = fork();
	if (!pid) {
		dup2(ask[0], 0);
		dup2(answer[1], 1);
		for (int fd = 3; fd < 10; fd++)
			close(fd);
		execl(argv[0], argv[0], "child", NULL);
		_exit(9);
	}
	close(ask[0]);
	close(answer[1]);
	char b[16];
	snprintf(b, sizeof(b), "%d", pid);
	if (pid < 0 || put("/tmp/cg/a/cgroup.procs", b)) {
		perror("a child in the group");
		return 2;
	}
	if (write(ask[1], "?", 1) != 1 || read(answer[0], before, sizeof(before)) != sizeof(before)) {   /* it runs */
		perror("the child does not begin");
		return 4;
	}
	for (int i = 0; i < 3; i++)
		if (put("/tmp/cg/a/cgroup.freeze", "1") || !frozen(1) || put("/tmp/cg/a/cgroup.freeze", "0") || !frozen(0)) {
			printf("FAIL: round %d, the group does not freeze or thaw\n", i);
			return 6;
		}
	for (double end = now() + SECONDS; now() < end; thaws++)
		if (put("/tmp/cg/a/cgroup.freeze", "1") || put("/tmp/cg/a/cgroup.freeze", "0")) {
			perror("cgroup.freeze");
			return 3;
		}
	for (int i = 0; i < 2; i++) {
		if (write(ask[1], "?", 1) != 1 || read(answer[0], i ? after : before, sizeof(before)) != sizeof(before)) {
			perror("the child does not answer");
			return 4;
		}
		if (!i)
			usleep(300000);
	}
	for (int i = 0; i < WORKERS; i++) {
		printf("thread %d: %u calls, %u of them after the last thaw\n", i, after[i], after[i] - before[i]);
		bad |= after[i] == before[i];
	}
	kill(pid, SIGKILL);
	waitpid(pid, NULL, 0);
	umount("/tmp/cg");
	printf("%s: thawed %u times\n", bad ? "FAIL, a thread stands still" : "ok", thaws);
	return bad || thaws < 100 ? 5 : 0;
}
