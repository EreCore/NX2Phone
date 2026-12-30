/* SPDX-License-Identifier: GPL-2.0-or-later
 * init has to be process 1: it writes /proc/1/oom_score_adj, CgroupSetup()
 * refuses any other (libprocessgroup/setup/cgroup_map_write.cpp), and orphans
 * have to come to it. The kernel's own process 1 is the host's task, so init
 * needs a pid namespace of its own. This test makes one and looks at every
 * number a process gets to see in it.
 * Project maintainer: EreCore (Dean Schroeder) */
#define _GNU_SOURCE
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>

#include "step.h"

/* what the processes inside report, over a pipe: a fork child of the runtime
 * has its own copy of everything else */
struct report { int who, pid, tid, ppid, forked, reaped, status, extra; };
static int rep;

static void tell(int who, int forked, int reaped, int status, int extra)
{
	struct report r = { who, getpid(), (int)syscall(SYS_gettid), getppid(), forked, reaped, status, extra };
	if (write(rep, &r, sizeof(r)) != sizeof(r))
		_exit(99);
}

static void *thread_tid(void *arg)
{
	*(int *)arg = (int)syscall(SYS_gettid);
	return NULL;
}

static int proc_number(const char *path)
{
	char b[64] = "";
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return -errno;
	ssize_t n = read(fd, b, sizeof(b) - 1);
	close(fd);
	return n > 0 ? atoi(b) : -1;
}

static void first(void)
{
	int st = 0, tid = 0;
	/* a child */
	pid_t c = fork();
	if (!c) {
		tell(2, 0, 0, 0, 0);
		_exit(7);
	}
	int w = waitpid(c, &st, 0);
	tell(1, c, w, st, 0);

	/* an orphan: its parent ends first, so process 1 has to get it */
	pid_t mid = fork();
	if (!mid) {
		pid_t g = fork();
		if (!g) {
			for (int i = 0; i < 200 && getppid() != 1; i++)
				usleep(10000);
			tell(4, 0, 0, 0, 0);
			_exit(9);
		}
		_exit(0);
	}
	waitpid(mid, &st, 0);
	st = 0;
	w = waitpid(-1, &st, 0);
	tell(3, mid, w, st, 0);

	/* a thread of process 1, and what the numbers do in a system call */
	pthread_t th;
	if (!pthread_create(&th, NULL, thread_tid, &tid))
		pthread_join(th, NULL);
	int k = kill(getpid(), 0) ? -errno : 0;
	tell(5, tid, k, 0, 0);

	/* /proc of this namespace */
	int m = unshare(CLONE_NEWNS) ? -errno : 0;
	if (!m)
		m = mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL) ? -errno : 0;
	if (!m)
		m = mount("proc", "/proc", "proc", 0, NULL) ? -errno : 0;
	tell(6, m, proc_number("/proc/self/stat"), proc_number("/proc/1/oom_score_adj"),
	     access("/proc/1/ns/pid", F_OK) ? -errno : 0);
	_exit(0);
}

int main(int argc, char **argv)
{
	sc_init(argc, argv);
	int p[2];
	call(NULL, pipe2(p, O_CLOEXEC));
	rep = p[1];
	step(getpid() > 1, NULL, "before: pid %d (1 is the task of the host)", getpid());
	call(NULL, unshare(CLONE_NEWPID));
	fflush(NULL);
	pid_t c = fork();
	if (!c) {
		alarm(15);
		first();
	}
	close(p[1]);
	step(c > 1, "pid-ns", "fork() gives the child its own number: %d (not 1)", c);
	struct report r;
	int seen = 0;
	while (read(p[0], &r, sizeof(r)) == sizeof(r)) {
		seen |= 1 << r.who;
		switch (r.who) {
		case 1:
			step(r.pid == 1 && r.tid == 1 && r.ppid == 0, "pid-ns", "first process: pid %d tid %d ppid %d (1 1 0)", r.pid, r.tid, r.ppid);
			step(r.forked == 2 && r.reaped == 2 && r.status == 7 << 8, "pid-ns", "its child: fork %d wait %d status %#x (2 2 0x700)", r.forked, r.reaped, r.status);
			break;
		case 2: step(r.pid == 2 && r.ppid == 1, "pid-ns", "the child sees pid %d ppid %d (2 1)", r.pid, r.ppid); break;
		case 3: step(r.forked == 3 && r.reaped == 4 && r.status == 9 << 8, "pid-ns", "orphan: middle %d, collected %d status %#x (3 4 0x900)", r.forked, r.reaped, r.status); break;
		case 4: step(r.pid == 4 && r.ppid == 1, "pid-ns", "the orphan sees pid %d ppid %d (4 1)", r.pid, r.ppid); break;
		case 5: step(r.forked == 5 && !r.reaped, "pid-ns", "Thread tid %d (5), kill(getpid(), 0) = %d", r.forked, r.reaped); break;
		case 6: step(!r.forked && r.reaped == 1 && r.extra == 0, "pid-ns", "/proc in the namespace: mount %d, self %d (1), oom_score_adj %d, ns/pid %d", r.forked, r.reaped, r.status, r.extra); break;
		}
	}
	step(seen == 0x7e, "pid-ns", "all messages arrived (%#x of 0x7e)", seen);
	int st = 0;
	pid_t w = waitpid(c, &st, 0);
	step(w == c && WIFEXITED(st) && !WEXITSTATUS(st), "pid-ns", "first process ended: wait %d status %#x", w, st);
	return sc_end();
}
