/* SPDX-License-Identifier: GPL-2.0-or-later
 * init selinux_setup and what the services ask of the kernel afterwards,
 * with the real policy: the package's, with our vendor part (os/init/policy).
 * The calls are those of libselinux: security_load_policy, getcon, setcon,
 * setexeccon, setfscreatecon, setsockcreatecon, security_compute_create,
 * selinux_status_open, and fsetxattr as the property area uses it.
 * Project maintainer: EreCore (Dean Schroeder) */
#define _GNU_SOURCE
#include <fcntl.h>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <sys/xattr.h>

#include "step.h"

#define SELF "/usr/bin/init_selinux"
#define FS "/sys/fs/selinux"

static int get(const char *path, char *out, size_t n)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return -1;
	ssize_t r = read(fd, out, n - 1);
	close(fd);
	out[r > 0 ? r : 0] = 0;
	return (int)r;
}

static int put(const char *path, const char *text)   /* as libselinux: with the 0, "" is nothing */
{
	int fd = open(path, O_RDWR | O_CLOEXEC);
	if (fd < 0)
		return -1;
	ssize_t r = write(fd, *text ? text : NULL, *text ? strlen(text) + 1 : 0);
	int e = errno;
	close(fd);
	errno = e;
	return r < 0 ? -1 : 0;
}

/* runs prog and gives the context it reports */
static const char *run(const char *prog, const char *exec_con)
{
	static char got[128];
	int p[2];
	got[0] = 0;
	if (pipe(p))
		return "pipe";
	pid_t c = fork();
	if (!c) {
		dup2(p[1], 1);
		if (exec_con && put("/proc/thread-self/attr/exec", exec_con))
			_exit(9);
		execl(prog, prog, "--who", (char *)NULL);
		_exit(127);
	}
	close(p[1]);
	ssize_t n = read(p[0], got, sizeof(got) - 1);
	got[n > 0 ? n : 0] = 0;
	close(p[0]);
	int st = 0;
	waitpid(c, &st, 0);
	if (!got[0])
		snprintf(got, sizeof(got), "status %#x", st);
	return got;
}

static void *idle(void *a)
{
	pause();
	return a;
}

int main(int argc, char **argv)
{
	char b[512];
	if (argc > 1 && !strcmp(argv[1], "--who")) {
		get("/proc/self/attr/current", b, sizeof(b));
		return write(1, b, strlen(b)) < 1;
	}
	sc_init(argc, argv);
	mkdir(FS, 0755);
	if (access(FS "/load", F_OK))
		call(NULL, mount("selinuxfs", FS, "selinuxfs", 0, NULL));
	get("/proc/self/attr/current", b, sizeof(b));
	step(!strcmp(b, "kernel"), NULL, "before the policy: %s", b);

	/* the whole policy in one write, as security_load_policy does */
	struct stat st;
	int fd = (int)call(NULL, open("/etc/policy", O_RDONLY | O_CLOEXEC));
	if (fd < 0 || fstat(fd, &st))
		return sc_end();
	char *pol = malloc((size_t)st.st_size);
	step(read(fd, pol, (size_t)st.st_size) == st.st_size, NULL, "policy read, %ld bytes", (long)st.st_size);
	close(fd);
	fd = (int)call(NULL, open(FS "/load", O_RDWR | O_CLOEXEC));
	double t0 = now_ms();
	ssize_t w = write(fd, pol, (size_t)st.st_size);
	step(w == st.st_size, NULL, "policy loaded in %.0f ms: %zd", now_ms() - t0, w);
	close(fd);
	free(pol);
	get(FS "/enforce", b, sizeof(b));
	step(b[0] == '0', NULL, "mode: %s (0 is permissive)", b);
	get(FS "/policyvers", b, sizeof(b));
	step(atoi(b) >= 30, NULL, "the kernel knows policies up to version %s", b);
	get("/proc/self/attr/current", b, sizeof(b));
	step(!strcmp(b, "u:r:kernel:s0"), NULL, "after that: %s", b);

	/* the status page servicemanager and init map (selinux_status_open) */
	fd = (int)call(NULL, open(FS "/status", O_RDONLY | O_CLOEXEC));
	uint32_t *sp = mmap(NULL, 4096, PROT_READ, MAP_SHARED, fd, 0);
	int e = errno;
	int page = sp != MAP_FAILED && sp[0] == 1 && !(sp[1] & 1) && sp[2] == 0 && sp[3] >= 1;
	errno = sp == MAP_FAILED ? e : 0;
	step(page, "status-page", "status page: %s", sp == MAP_FAILED ? "mmap fails, libselinux takes netlink then" :
	     page ? "version 1, permissive, one policy" : "mapped, but without the contents of the kernel");
	if (sp != MAP_FAILED)
		printf("        version %u sequence %u enforcing %u policyload %u deny_unknown %u\n", sp[0], sp[1], sp[2], sp[3], sp[4]);
	close(fd);
	int nl = socket(PF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, 7 /* NETLINK_SELINUX */);
	step(nl >= 0, NULL, "the other way of libselinux: netlink socket");
	close(nl);

	/* labels on tmpfs: without them the property area does not start (LOG(FATAL)) */
	mkdir("/dev/probe", 0755);
	call(NULL, mount("tmpfs", "/dev/probe", "tmpfs", MS_NOSUID, "mode=0755"));
	const char *want = "u:object_r:properties_serial:s0";
	fd = (int)call(NULL, open("/dev/probe/p", O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC | O_EXCL, 0444));
	call(NULL, fsetxattr(fd, "security.selinux", want, strlen(want) + 1, 0));
	ssize_t n = fgetxattr(fd, "security.selinux", b, sizeof(b) - 1);
	b[n > 0 ? n : 0] = 0;
	step(!strcmp(b, want), NULL, "label on tmpfs: %s", b);
	close(fd);
	call(NULL, put("/proc/thread-self/attr/fscreate", "u:object_r:socket_device:s0"));
	call(NULL, mkdir("/dev/probe/socket", 0755));
	call(NULL, put("/proc/thread-self/attr/fscreate", ""));
	n = getxattr("/dev/probe/socket", "security.selinux", b, sizeof(b) - 1);
	b[n > 0 ? n : 0] = 0;
	step(!strcmp(b, "u:object_r:socket_device:s0"), NULL, "setfscreatecon, then mkdir: %s", b);

	/* a socket made for a service carries the service's context to its clients */
	call(NULL, put("/proc/thread-self/attr/sockcreate", "u:r:logd:s0"));
	int ls = (int)call(NULL, socket(PF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0));
	call(NULL, put("/proc/thread-self/attr/sockcreate", ""));
	struct sockaddr_un a = { .sun_family = AF_UNIX, .sun_path = "/dev/probe/s" };
	call(NULL, bind(ls, (struct sockaddr *)&a, sizeof(a)));
	call(NULL, listen(ls, 4));
	int cs = (int)call(NULL, socket(PF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0));
	call(NULL, connect(cs, (struct sockaddr *)&a, sizeof(a)));
	socklen_t sl = sizeof(b) - 1;
	memset(b, 0, sizeof(b));
	getsockopt(cs, SOL_SOCKET, SO_PEERSEC, b, &sl);
	step(!strcmp(b, "u:r:logd:s0"), NULL, "SO_PEERSEC at the caller: %s", b);
	int as = (int)call(NULL, accept4(ls, NULL, NULL, SOCK_CLOEXEC));
	sl = sizeof(b) - 1;
	memset(b, 0, sizeof(b));
	getsockopt(as, SOL_SOCKET, SO_PEERSEC, b, &sl);
	step(!strcmp(b, "u:r:kernel:s0"), NULL, "SO_PEERSEC at the service (checks properties): %s", b);

	/* the domain init computes for a service */
	fd = (int)call(NULL, open(FS "/create", O_RDWR | O_CLOEXEC));
	get(FS "/class/process/index", b, sizeof(b));
	int cls = atoi(b);
	snprintf(b, sizeof(b), "u:r:init:s0 u:object_r:logd_exec:s0 %d", cls);
	call(NULL, write(fd, b, strlen(b)));
	n = read(fd, b, sizeof(b) - 1);
	b[n > 0 ? n : 0] = 0;
	step(!strcmp(b, "u:r:logd:s0"), NULL, "init + logd_exec gives %s", b);
	close(fd);

	/* what a program is after exec */
	const char *g = run(SELF, NULL);
	step(!strcmp(g, "u:r:kernel:s0"), NULL, "exec without a transition: %s", g);
	g = run(SELF, "u:r:logd:s0");
	step(!strcmp(g, "u:r:logd:s0"), "exec-context", "setexeccon(logd), then exec: %s", g);
	int in = open(SELF, O_RDONLY | O_CLOEXEC), out = open("/data/init", O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0755);
	for (ssize_t r; (r = read(in, b, sizeof(b))) > 0;)
		if (write(out, b, (size_t)r) != r)
			break;
	close(in);
	close(out);
	call(NULL, setxattr("/data/init", "security.selinux", "u:object_r:init_exec:s0", 24, 0));
	g = run("/data/init", NULL);
	step(!strcmp(g, "u:r:init:s0"), "exec-context", "file started with init_exec: %s", g);

	/* setcon: the way a Java process gets its domain; refused with threads */
	pid_t c = fork();
	if (!c)
		_exit(put("/proc/thread-self/attr/current", "u:r:shell:s0") ? 1 :
		      (get("/proc/self/attr/current", b, sizeof(b)), strcmp(b, "u:r:shell:s0") ? 2 : 0));
	int ws = 0;
	waitpid(c, &ws, 0);
	step(ws == 0, "setcon", "setcon with one thread: status %#x", ws);
	pthread_t th;
	pthread_create(&th, NULL, idle, NULL);
	int r = put("/proc/thread-self/attr/current", "u:r:shell:s0");
	step(r && errno == EPERM, NULL, "setcon with two threads is refused (EPERM), also when permissive");
	return sc_end();
}
