/* SPDX-License-Identifier: GPL-2.0-or-later
 * Bad pointers in system calls: each has to end like on any Linux, and never
 * with the program (WP15).
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * Prints one line per call and pointer. The same source runs on the PC's own
 * Linux (tests/pointer/compare.sh), the two outputs must be the same.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/futex.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/timerfd.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

static int wrong, calls;

static void line(const char *what, const char *how, long r, long want)
{
	int e = r < 0 ? errno : 0;
	calls++;
	if (r < 0)
		r = -e;
	if (r != want) {
		wrong++;
		printf("ERROR ");
	}
	printf("%s %s = %ld\n", what, how, r);
}
#define T(what, call) do { errno = 0; long r_ = (long)(call); line(what, how, r_, -EFAULT); } while (0)

/* every call with one bad pointer p; the others are good */
static void all(const char *how, void *p, int file, int dir)
{
	int pp[2], sp[2], ep = epoll_create1(0), un = socket(AF_UNIX, SOCK_STREAM, 0), tf = timerfd_create(CLOCK_MONOTONIC, 0);
	char b[4096];
	struct iovec bad = { p, 16 };
	struct msghdr mh = { .msg_iov = &bad, .msg_iovlen = 1 }, mn = { .msg_name = p, .msg_namelen = 16, .msg_iov = &(struct iovec){ b, 4 }, .msg_iovlen = 1 };
	struct epoll_event ev = { .events = EPOLLIN };
	socklen_t sl = 16;
	uint64_t mask = 0;
	struct timespec now = { 0, 0 };
	if (pipe(pp) || socketpair(AF_UNIX, SOCK_STREAM, 0, sp))
		return;
	(void)!write(pp[1], "0123456789abcdef", 16);
	(void)!write(sp[1], "0123456789abcdef", 16);
	epoll_ctl(ep, EPOLL_CTL_ADD, pp[0], &ev);
	T("read(file)", syscall(SYS_read, file, p, 16));
	T("pread64", syscall(SYS_pread64, file, p, 16, 0));
	T("pwrite64", syscall(SYS_pwrite64, file, p, 16, 64));
	T("read(pipe)", syscall(SYS_read, pp[0], p, 16));
	T("write(pipe)", syscall(SYS_write, pp[1], p, 16));
	T("readv(iov)", syscall(SYS_readv, file, p, 1));
	T("preadv(base)", syscall(SYS_preadv, file, &bad, 1, 0, 0));
	T("writev(base)", syscall(SYS_writev, pp[1], &bad, 1));
	T("openat", syscall(SYS_openat, AT_FDCWD, p, O_RDONLY));
	T("faccessat", syscall(SYS_faccessat, AT_FDCWD, p, 0));
	T("newfstatat(path)", syscall(SYS_newfstatat, AT_FDCWD, p, b, 0));
	T("newfstatat(buf)", syscall(SYS_newfstatat, AT_FDCWD, "/", p, 0));
	T("fstat", syscall(SYS_fstat, file, p));
	T("statx(buf)", syscall(SYS_statx, AT_FDCWD, "/", 0, 0x7ff, p));
	T("statfs(path)", syscall(SYS_statfs, p, b));
	T("statfs(buf)", syscall(SYS_statfs, "/", p));
	T("getcwd", syscall(SYS_getcwd, p, 100));
	T("readlinkat(path)", syscall(SYS_readlinkat, AT_FDCWD, p, b, 100));
	T("readlinkat(buf)", syscall(SYS_readlinkat, AT_FDCWD, "/proc/self/exe", p, 100));
	T("mkdirat", syscall(SYS_mkdirat, AT_FDCWD, p, 0700));
	T("unlinkat", syscall(SYS_unlinkat, AT_FDCWD, p, 0));
	T("chdir", syscall(SYS_chdir, p));
	T("getdents64", syscall(SYS_getdents64, dir, p, 4096));
	lseek(dir, 0, SEEK_SET);
	T("uname", syscall(SYS_uname, p));
	T("clock_gettime", syscall(SYS_clock_gettime, 1, p));
	T("clock_getres", syscall(SYS_clock_getres, 1, p));
	T("gettimeofday", syscall(SYS_gettimeofday, p, NULL));
	T("nanosleep", syscall(SYS_nanosleep, p, NULL));
	T("clock_nanosleep", syscall(SYS_clock_nanosleep, 1, 0, p, NULL));
	T("getrandom", syscall(SYS_getrandom, p, 16, 0));
	T("pipe2", syscall(SYS_pipe2, p, 0));
	T("ppoll", syscall(SYS_ppoll, p, 1, &now, NULL, 0));
	T("pselect6", syscall(SYS_pselect6, 1, p, NULL, NULL, &now, NULL));
	T("epoll_ctl", syscall(SYS_epoll_ctl, ep, EPOLL_CTL_ADD, sp[0], p));
	T("epoll_pwait", syscall(SYS_epoll_pwait, ep, p, 1, 0, NULL, 8));
	T("socketpair", syscall(SYS_socketpair, AF_UNIX, SOCK_STREAM, 0, p));
	T("bind", syscall(SYS_bind, un, p, 16));
	T("connect", syscall(SYS_connect, un, p, 16));
	T("getsockname(len)", syscall(SYS_getsockname, un, b, p));
	T("getsockname(name)", syscall(SYS_getsockname, un, p, &sl));
	T("sendto", syscall(SYS_sendto, sp[1], p, 16, 0, NULL, 0));
	T("recvfrom", syscall(SYS_recvfrom, sp[0], p, 16, MSG_DONTWAIT, NULL, NULL));
	T("sendmsg", syscall(SYS_sendmsg, sp[1], p, 0));
	T("sendmsg(base)", syscall(SYS_sendmsg, sp[1], &mh, 0));
	T("sendmsg(name)", syscall(SYS_sendmsg, sp[1], &mn, 0));
	T("recvmsg", syscall(SYS_recvmsg, sp[0], p, MSG_DONTWAIT));
	T("setsockopt", syscall(SYS_setsockopt, sp[0], SOL_SOCKET, SO_RCVBUF, p, 4));
	T("getsockopt", syscall(SYS_getsockopt, sp[0], SOL_SOCKET, SO_TYPE, p, &sl));
	T("rt_sigaction(new)", syscall(SYS_rt_sigaction, SIGUSR1, p, NULL, 8));
	T("rt_sigaction(old)", syscall(SYS_rt_sigaction, SIGUSR1, NULL, p, 8));
	T("rt_sigprocmask", syscall(SYS_rt_sigprocmask, SIG_BLOCK, p, NULL, 8));
	T("rt_sigprocmask(old)", syscall(SYS_rt_sigprocmask, SIG_BLOCK, &mask, p, 8));
	T("sigaltstack", syscall(SYS_sigaltstack, p, NULL));
	T("execve(path)", syscall(SYS_execve, p, NULL, NULL));
	T("execve(argv)", syscall(SYS_execve, "/proc/self/exe", p, NULL));
	T("prlimit64", syscall(SYS_prlimit64, 0, 7, NULL, p));
	T("getrusage", syscall(SYS_getrusage, 0, p));
	T("times", syscall(SYS_times, p));
	T("sysinfo", syscall(SYS_sysinfo, p));
	T("memfd_create", syscall(SYS_memfd_create, p, 0));
	T("timerfd_settime", syscall(SYS_timerfd_settime, tf, 0, p, NULL));
	T("getcpu", syscall(SYS_getcpu, p, NULL, NULL));
	if (!((uintptr_t)p & 3))   /* a crooked one is EINVAL already */
		T("futex(wait)", syscall(SYS_futex, p, FUTEX_WAIT, 0, &now));
	pid_t c = fork();
	if (!c)
		_exit(0);
	siginfo_t si;
	waitid(P_PID, (id_t)c, &si, WEXITED | WNOWAIT);
	T("wait4(status)", syscall(SYS_wait4, c, p, 0, NULL));
	waitpid(c, NULL, 0);
	close(pp[0]); close(pp[1]); close(sp[0]); close(sp[1]); close(ep); close(un); close(tf);
}

int main(void)
{
	char name[] = "/tmp/pointer.XXXXXX", data[64];
	int file = mkstemp(name), dir = open("/", O_RDONLY | O_DIRECTORY);
	setvbuf(stdout, NULL, _IOLBF, 0);
	unlink(name);
	memset(data, 'x', sizeof(data));
	(void)!pwrite(file, data, sizeof(data), 0);
	/* readable and writable | nothing | read-only | unmapped */
	char *m = mmap(NULL, 4 * 65536, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (m == MAP_FAILED || file < 0 || mprotect(m + 65536, 65536, PROT_NONE) || mprotect(m + 2 * 65536, 65536, PROT_READ) ||
	    munmap(m + 3 * 65536, 65536)) {
		perror("prepare");
		return 2;
	}
	all("1", (void *)1, file, dir);
	all("4092", (void *)4092, file, dir);
	all("PROT_NONE", m + 65536 + 128, file, dir);
	all("removed", m + 3 * 65536 + 128, file, dir);
	all("fern", (void *)0x7000deadbee0, file, dir);
	/* read-only memory: what the kernel writes is refused, what it reads is fine */
#define how "read-only"
	T("pread64", syscall(SYS_pread64, file, m + 2 * 65536, 16, 0));
	T("uname", syscall(SYS_uname, m + 2 * 65536));
	line("pwrite64", how, syscall(SYS_pwrite64, file, m + 2 * 65536, 16, 64), 16);
#undef how
#define how "half"
	/* the last 16 bytes before memory that is not there: as much as fits */
	line("pread64", how, syscall(SYS_pread64, file, m + 65536 - 16, 32, 0), 16);
	line("pwrite64", how, syscall(SYS_pwrite64, file, m + 65536 - 16, 32, 64), 16);
	line("contents", how, memcmp(m + 65536 - 16, data, 16), 0);
#undef how
	printf("%d calls, %d wrong\n", calls, wrong);
	return wrong ? 1 : 0;
}
