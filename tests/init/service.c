/* SPDX-License-Identifier: GPL-2.0-or-later
 * One service start as init makes it (system/core/init/service.cpp
 * Service::Start, RunService, SetProcessAttributesAndCaps; capabilities.cpp
 * SetCapsForExec; libprocessgroup createProcessGroup, KillProcessGroup;
 * sigchld_handler.cpp ReapOneProcess), then the same many times for the cost.
 *
 * init has threads of its own at that point (the property service), and the
 * fork child waits on a pipe that the parent writes after the fork: neither
 * vfork nor "the parent waits until exec" would do.
 * Project maintainer: EreCore (Dean Schroeder) */
#define _GNU_SOURCE
#include <dirent.h>
#include <fcntl.h>
#include <grp.h>
#include <linux/capability.h>
#include <linux/ioprio.h>
#include <linux/securebits.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <sys/wait.h>

#include "step.h"

#define SELF "/usr/bin/init_service"
#define CG "/sys/fs/cgroup"
#define CAP(c) (1ULL << (c))
#define WANT (CAP(CAP_KILL) | CAP(CAP_SYS_NICE) | CAP(CAP_BLOCK_SUSPEND))

/* ---- the service: says what it got ---- */
struct got {
	int uid, gid, groups, pgid_ok, umask, prio, oom, fds, sigblocked, ctl;
	uint64_t eff, prm, inh, amb, bnd;
	unsigned securebits;
	char cg[96];
};

static uint64_t status_hex(const char *name)
{
	char b[4096];
	int fd = open("/proc/self/status", O_RDONLY | O_CLOEXEC);
	ssize_t n = fd >= 0 ? read(fd, b, sizeof(b) - 1) : -1;
	if (fd >= 0)
		close(fd);
	if (n <= 0)
		return ~0ULL;
	b[n] = 0;
	char *p = strstr(b, name);
	return p ? strtoull(p + strlen(name), NULL, 16) : ~0ULL;
}

static int file_int(const char *p)
{
	char b[32] = "";
	int fd = open(p, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return -9999;
	ssize_t n = read(fd, b, sizeof(b) - 1);
	close(fd);
	return n > 0 ? atoi(b) : -9999;
}

static int service_main(int out)
{
	struct got g = { .uid = (int)getuid(), .gid = (int)getgid(), .pgid_ok = getpgrp() == getpid() };
	g.groups = getgroups(0, NULL);
	g.umask = (int)umask(0);
	errno = 0;
	g.prio = getpriority(PRIO_PROCESS, 0);
	g.oom = file_int("/proc/self/oom_score_adj");
	DIR *d = opendir("/proc/self/fd");
	for (struct dirent *e; d && (e = readdir(d));)
		g.fds += e->d_name[0] != '.' && atoi(e->d_name) != dirfd(d);
	if (d)
		closedir(d);
	sigset_t s;
	sigprocmask(SIG_BLOCK, NULL, &s);
	g.sigblocked = sigismember(&s, SIGCHLD) || sigismember(&s, SIGTERM);
	const char *env = getenv("ANDROID_SOCKET_probe");
	struct stat st;
	g.ctl = env && !fstat(atoi(env), &st) && S_ISSOCK(st.st_mode) && listen(atoi(env), 4) == 0;
	g.eff = status_hex("CapEff:\t");
	g.prm = status_hex("CapPrm:\t");
	g.inh = status_hex("CapInh:\t");
	g.amb = status_hex("CapAmb:\t");
	g.bnd = status_hex("CapBnd:\t");
	g.securebits = (unsigned)prctl(PR_GET_SECUREBITS);
	int fd = open("/proc/self/cgroup", O_RDONLY | O_CLOEXEC);
	if (fd >= 0) {
		ssize_t n = read(fd, g.cg, sizeof(g.cg) - 1);
		if (n > 0)
			g.cg[strcspn(g.cg, "\n")] = 0;
		close(fd);
	}
	if (write(out, &g, sizeof(g)) != sizeof(g))
		return 98;
	pause();
	return 97;
}

/* ---- init's side ---- */
static int sigchld_fd = -1, epfd = -1;

static void unblock_signals(void)   /* init.cpp UnblockSignals, by pthread_atfork */
{
	sigset_t m;
	signal(SIGCHLD, SIG_DFL);
	sigemptyset(&m);
	sigaddset(&m, SIGCHLD);
	sigaddset(&m, SIGTERM);
	sigprocmask(SIG_UNBLOCK, &m, NULL);
}

static void *property_thread(void *arg)   /* waits in epoll like PropertyServiceThread */
{
	struct epoll_event ev;
	int ep = epoll_create1(EPOLL_CLOEXEC), fd = *(int *)arg;
	epoll_ctl(ep, EPOLL_CTL_ADD, fd, &(struct epoll_event){ .events = EPOLLIN });
	while (epoll_wait(ep, &ev, 1, -1) < 1)
		;
	close(ep);
	return NULL;
}

static int write_file(const char *path, const char *text)
{
	int fd = open(path, O_WRONLY | O_CLOEXEC);
	if (fd < 0)
		return -1;
	ssize_t n = write(fd, text, strlen(text));
	int e = errno;
	close(fd);
	errno = e;
	return n == (ssize_t)strlen(text) ? 0 : -1;
}

static int mkdir_chown(const char *path)   /* libprocessgroup MkdirAndChown */
{
	if (mkdir(path, 0755))
		return errno == EEXIST ? 0 : -1;
	DIR *d = opendir(path);
	if (!d)
		return -1;
	int r = 0;
	for (struct dirent *e; (e = readdir(d));) {
		char f[256];
		if (!strcmp(e->d_name, ".."))
			continue;
		snprintf(f, sizeof(f), "%s/%s", path, e->d_name);
		r |= lchown(f, 1000, 1000) | fchmodat(AT_FDCWD, f, 0755, 0);
	}
	closedir(d);
	return r;
}

static int kernel_caps(uint64_t prm, uint64_t eff, uint64_t inh)
{
	struct __user_cap_header_struct h = { _LINUX_CAPABILITY_VERSION_3, 0 };
	struct __user_cap_data_struct d[2] = {
		{ (uint32_t)eff, (uint32_t)prm, (uint32_t)inh }, { (uint32_t)(eff >> 32), (uint32_t)(prm >> 32), (uint32_t)(inh >> 32) } };
	return (int)syscall(SYS_capset, &h, d);
}

/* the child between fork and exec; any failure ends it with a code of its own */
static void run_service(int activated, int ctl, int out, int uid, uint64_t keep)
{
	char v[16], *args[] = { SELF, "--service", v, NULL };
	umask(077);
	setenv("ANDROID_SOCKET_probe", (snprintf(v, sizeof(v), "%d", ctl), v), 1);
	fcntl(ctl, F_SETFD, 0);
	fcntl(out, F_SETFD, 0);
	char c = 0;
	if (read(activated, &c, 1) != 1 || c != 'a')   /* until the cgroups are there */
		_exit(100);
	close(activated);
	if (keep && uid) {
		long sb = prctl(PR_GET_SECUREBITS);
		if (sb < 0 || prctl(PR_SET_SECUREBITS, sb | SECBIT_KEEP_CAPS | SECBIT_KEEP_CAPS_LOCKED))
			_exit(101);
	}
	if (syscall(SYS_ioprio_set, IOPRIO_WHO_PROCESS, 0, IOPRIO_PRIO_VALUE(IOPRIO_CLASS_BE, 2)))
		_exit(102);
	if (setpgid(0, 0))
		_exit(103);
	int nul = open("/dev/null", O_RDWR | O_CLOEXEC);
	dup2(nul, 0); dup2(nul, 1); dup2(nul, 2);
	struct rlimit rl = { 32768, 32768 };
	if (setrlimit(RLIMIT_NOFILE, &rl))
		_exit(104);
	gid_t gr[] = { 1000, 3009 };
	if (setresgid((gid_t)uid, (gid_t)uid, (gid_t)uid) || setgroups(2, gr) || (uid && setresuid((uid_t)uid, (uid_t)uid, (uid_t)uid)))
		_exit(105);
	if (setpriority(PRIO_PROCESS, 0, -4) && uid == 0)
		_exit(106);
	if (keep) {   /* SetCapsForExec: only permitted, inheritable and ambient stay */
		if (kernel_caps(keep | CAP(CAP_SETPCAP), CAP(CAP_SETPCAP), keep))
			_exit(107);
		for (int i = 0; prctl(PR_CAPBSET_READ, i) >= 0; i++)
			if (!(keep >> i & 1) && prctl(PR_CAPBSET_DROP, i))
				_exit(108);
		if (kernel_caps(keep, 0, keep))
			_exit(109);
		for (int i = 0; i < 64; i++)
			if ((keep >> i & 1) && prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_RAISE, i, 0, 0))
				_exit(110);
	}
	snprintf(v, sizeof(v), "%d", out);
	execv(args[0], args);
	_exit(127);
}

static int service_socket(void)   /* util.cpp CreateSocket */
{
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	snprintf(a.sun_path, sizeof(a.sun_path), "/dev/socket/probe");
	int fd = socket(PF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0), on = 1;
	unlink(a.sun_path);
	if (fd < 0 || setsockopt(fd, SOL_SOCKET, SO_PASSCRED, &on, sizeof(on)) ||
	    bind(fd, (struct sockaddr *)&a, sizeof(a)) || lchown(a.sun_path, 1000, 1000))
		return -1;
	/* bionic's fchmodat(AT_SYMLINK_NOFOLLOW): an O_PATH descriptor and /proc/self/fd */
	int pfd = open(a.sun_path, O_PATH | O_NOFOLLOW | O_CLOEXEC);
	char link[64];
	snprintf(link, sizeof(link), "/proc/self/fd/%d", pfd);
	int r = pfd < 0 ? -1 : chmod(link, 0660);
	close(pfd);
	return r ? -1 : fd;
}

static pid_t start(int uid, uint64_t keep, int ctl, int *out, const char **where)
{
	int act[2], rp[2];
	char path[160], num[16];
	*where = "pipe";
	if (pipe(act) || pipe2(rp, O_CLOEXEC))
		return -1;
	*where = "fork";
	pid_t p = fork();
	if (!p) {
		close(act[1]);
		close(rp[0]);
		run_service(act[0], ctl, rp[1], uid, keep);
	}
	close(act[0]);
	close(rp[1]);
	if (p < 0)
		return -1;
	*where = "oom_score_adj";
	snprintf(path, sizeof(path), "/proc/%d/oom_score_adj", p);
	int bad = write_file(path, "-900");
	if (!bad) {
		*where = "cgroup";
		snprintf(path, sizeof(path), CG "/system/uid_%d", uid);
		bad = mkdir_chown(path);
		snprintf(path, sizeof(path), CG "/system/uid_%d/pid_%d", uid, p);
		bad |= mkdir_chown(path);
		snprintf(path + strlen(path), sizeof(path) - strlen(path), "/cgroup.procs");
		snprintf(num, sizeof(num), "%d", p);
		bad |= write_file(path, num);
	}
	int e = errno;
	if (write(act[1], bad ? "x" : "a", 1) != 1)
		bad = -1;
	close(act[1]);
	if (setpgid(p, p) && errno != EACCES && errno != ESRCH)
		bad = -1, *where = "setpgid";
	*out = rp[0];
	errno = e;
	return bad ? -p : p;
}

/* cgroup.kill, cgroup.events, waitid without and with reaping, rmdir */
static double stop(int uid, pid_t p, int say)
{
	char path[160], b[64] = "";
	double t0 = now_ms();
	snprintf(path, sizeof(path), CG "/system/uid_%d/pid_%d/cgroup.events", uid, p);
	int ev = open(path, O_RDONLY | O_CLOEXEC);
	snprintf(path, sizeof(path), CG "/system/uid_%d/pid_%d/cgroup.kill", uid, p);
	int k = write_file(path, "1");
	if (say)
		step(!k, NULL, "write cgroup.kill");
	struct pollfd pf = { .fd = ev, .events = POLLPRI };
	int pr = 0, empty = 0;
	while (!empty && now_ms() - t0 < 2200) {
		ssize_t n = pread(ev, b, sizeof(b) - 1, 0);
		b[n > 0 ? n : 0] = 0;
		empty = strstr(b, "populated 0") != NULL;
		if (!empty)
			pr = poll(&pf, 1, 200);
	}
	double dt = now_ms() - t0;
	if (say)
		step(empty, "cgroup-kill", "the process is gone after cgroup.kill (%.1f ms, poll %d)", dt, pr);
	close(ev);
	if (!empty)
		kill(p, SIGKILL);
	struct signalfd_siginfo si;
	struct epoll_event e;
	int w = epoll_wait(epfd, &e, 1, 2000);
	ssize_t rd = w == 1 ? read(sigchld_fd, &si, sizeof(si)) : -1;
	siginfo_t info = { 0 };
	int wi = waitid(P_ALL, 0, &info, WEXITED | WNOHANG | WNOWAIT), st = 0;
	pid_t wp = waitpid(p, &st, 0);
	if (say) {
		step(rd == sizeof(si) && si.ssi_signo == SIGCHLD, NULL, "SIGCHLD comes through signalfd (epoll %d)", w);
		step(!wi && info.si_pid == p && info.si_code == CLD_KILLED && info.si_status == SIGKILL, NULL,
		     "waitid(P_ALL, WNOWAIT): pid %d code %d status %d", info.si_pid, info.si_code, info.si_status);
		step(wp == p && WIFSIGNALED(st), NULL, "waitpid collects it after that: %#x", st);
	}
	snprintf(path, sizeof(path), CG "/system/uid_%d/pid_%d", uid, p);
	int rm = rmdir(path);
	if (say)
		step(!rm, NULL, "rmdir of the empty group");
	return now_ms() - t0;
}

int main(int argc, char **argv)
{
	if (argc > 2 && !strcmp(argv[1], "--service"))
		return service_main(atoi(argv[2]));
	sc_init(argc, argv);

	/* Service::CreateSigchldFd before any thread, then the two property threads */
	sigset_t m;
	sigemptyset(&m);
	sigaddset(&m, SIGCHLD);
	call(NULL, sigprocmask(SIG_BLOCK, &m, NULL));
	sigchld_fd = (int)call(NULL, signalfd(-1, &m, SFD_CLOEXEC));
	epfd = (int)call(NULL, epoll_create1(EPOLL_CLOEXEC));
	call(NULL, epoll_ctl(epfd, EPOLL_CTL_ADD, sigchld_fd, &(struct epoll_event){ .events = EPOLLIN | EPOLLPRI }));
	pthread_atfork(NULL, NULL, unblock_signals);
	int quit = eventfd(0, EFD_CLOEXEC);
	pthread_t th[2];
	for (int i = 0; i < 2; i++)
		step(!pthread_create(&th[i], NULL, property_thread, &quit), NULL, "Property-Thread %d", i + 1);

	call(NULL, mount("none", CG, "cgroup2", MS_NODEV | MS_NOEXEC | MS_NOSUID, NULL));
	call(NULL, mkdir(CG "/system", 0755));
	mkdir("/dev/socket", 0755);
	int ctl = service_socket();
	step(ctl >= 0, NULL, "service socket: bind, lchown, chmod through /proc/self/fd");

	/* memory init has: what a fork has to save */
	size_t heap = 12u << 20;
	char *mem = malloc(heap);
	memset(mem, 1, heap);

	static const struct { const char *name; int uid; uint64_t keep; } kinds[] = {
		{ "uid 1000 without capabilities", 1000, 0 }, { "uid 1069 with three capabilities", 1069, WANT }, { "root with three capabilities", 0, WANT } };
	for (unsigned i = 0; i < 3; i++) {
		int out = -1;
		const char *where = "";
		printf("-- %s\n", kinds[i].name);
		double t0 = now_ms();
		pid_t p = start(kinds[i].uid, kinds[i].keep, ctl, &out, &where);
		double t1 = now_ms();
		if (!step(p > 0, NULL, "service started, pid %d (%s, %.1f ms)", p, where, t1 - t0))
			continue;
		struct got g = { 0 };
		ssize_t n = read(out, &g, sizeof(g));
		close(out);
		if (!step(n == sizeof(g), NULL, "the service reports after %.1f ms (%zd bytes)", now_ms() - t0, n)) {
			int st = 0;
			waitpid(p, &st, 0);
			printf("   status %#x\n", st);
			continue;
		}
		step(g.uid == kinds[i].uid && g.gid == kinds[i].uid && g.groups == 2, NULL, "uid %d gid %d groups %d", g.uid, g.gid, g.groups);
		step(g.pgid_ok && g.umask == 077 && !g.sigblocked, NULL, "process group, umask %03o, signals free", g.umask);
		step(g.oom == -900, NULL, "oom_score_adj %d", g.oom);
		step(g.fds == 5 && g.ctl, NULL, "%d files open (0 1 2, socket, message), socket usable", g.fds);
		char want[96];
		snprintf(want, sizeof(want), "0::/system/uid_%d/pid_%d", kinds[i].uid, p);
		step(!strcmp(g.cg, want), NULL, "cgroup: %s", g.cg);
		uint64_t all = g.bnd, eff = kinds[i].keep ? kinds[i].keep : 0;
		step(g.eff == eff && g.prm == eff, "exec-rights", "rights after exec: eff %#llx prm %#llx, Linux gives %#llx",
		     (unsigned long long)g.eff, (unsigned long long)g.prm, (unsigned long long)eff);
		step(g.inh == eff && g.amb == eff && (!kinds[i].keep || all == eff), NULL, "inh %#llx amb %#llx bnd %#llx",
		     (unsigned long long)g.inh, (unsigned long long)g.amb, (unsigned long long)g.bnd);
		step(!(g.securebits & SECBIT_KEEP_CAPS), "exec-rights", "securebits %#x: KEEP_CAPS ends with exec", g.securebits);
		stop(kinds[i].uid, p, 1);
	}

	/* the cost of a start: heap of init 12 MiB and 48 MiB */
	for (int round = 0; round < 2; round++) {
		double st = 0, up = 0, down = 0;
		int good = 0, n = 15;
		for (int i = 0; i < n; i++) {
			int out = -1;
			const char *where = "";
			struct got g;
			double t0 = now_ms();
			pid_t p = start(1000, 0, ctl, &out, &where);
			st += now_ms() - t0;
			if (p > 0 && read(out, &g, sizeof(g)) == sizeof(g))
				good++;
			up += now_ms() - t0;
			close(out);
			down += p > 0 ? stop(1000, p, 0) : 0;
		}
		step(good == n, NULL, "%d of %d starts with a heap of %zu MiB: Start() %.1f ms, service runs after %.1f ms, end %.1f ms",
		     good, n, heap >> 20, st / n, up / n, down / n);
		if (!round) {
			free(mem);
			heap = 48u << 20;
			mem = malloc(heap);
			memset(mem, 2, heap);
		}
	}
	eventfd_write(quit, 2);
	for (int i = 0; i < 2; i++)
		pthread_join(th[i], NULL);
	return sc_end();
}
