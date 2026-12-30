/* SPDX-License-Identifier: GPL-2.0-or-later
 * The mount namespaces of init's second stage, call by call as in
 * system/core/init/mount_namespace.cpp (SetupMountNamespaces) and
 * init.cpp (MountExtraFilesystems), with a second thread running as init has
 * one for its property service by then.
 * Project maintainer: EreCore (Dean Schroeder) */
#define _GNU_SOURCE
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>

#include "step.h"

static int there(const char *p)
{
	struct stat st;
	return stat(p, &st) == 0;
}

static void ns_id(char *out, size_t n)
{
	ssize_t r = readlink("/proc/self/ns/mnt", out, n - 1);
	out[r > 0 ? r : 0] = 0;
}

static void touch(const char *p)
{
	int fd = open(p, O_CREAT | O_WRONLY | O_CLOEXEC, 0644);
	if (fd >= 0)
		close(fd);
}

static void *property_thread(void *arg)
{
	int fd = *(int *)arg;
	char c;
	while (read(fd, &c, 1) > 0)
		;
	return NULL;
}

/* what a service does between fork and exec: into the other namespace */
static int child_in(int fd, const char *marker, const char *self)
{
	pid_t p = fork();
	if (!p) {
		if (setns(fd, CLONE_NEWNS))
			_exit(20 + (errno & 63));
		execl(self, self, "--kind", marker, (char *)NULL);
		_exit(127);
	}
	int st = 0;
	if (p < 0 || waitpid(p, &st, 0) != p)
		return -1;
	return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
}

int main(int argc, char **argv)
{
	if (argc > 2 && !strcmp(argv[1], "--kind"))
		return there(argv[2]) ? 0 : 3;
	sc_init(argc, argv);
	const char *self = "/usr/bin/init_ns";
	int pip[2];
	pthread_t th;
	call(NULL, pipe2(pip, O_CLOEXEC));
	step(pthread_create(&th, NULL, property_thread, &pip[0]) == 0, NULL, "second thread");

	/* init.cpp MountExtraFilesystems */
	mkdir("/apex", 0755); mkdir("/bootstrap-apex", 0755); mkdir("/linkerconfig", 0755);
	call(NULL, mount("tmpfs", "/apex", "tmpfs", MS_NOEXEC | MS_NOSUID | MS_NODEV, "mode=0755,uid=0,gid=0"));
	call(NULL, mount("tmpfs", "/bootstrap-apex", "tmpfs", MS_NOEXEC | MS_NOSUID | MS_NODEV, "mode=0755,uid=0,gid=0"));
	call(NULL, mount("tmpfs", "/linkerconfig", "tmpfs", MS_NOEXEC | MS_NOSUID | MS_NODEV, "mode=0755,uid=0,gid=0"));

	/* the host may have only chroot'ed into the disk: setns() then leads to
	 * the kernel's own first root, where nothing of the system is */
	char a[64], b[64], c[64];
	int own = (int)call(NULL, open("/proc/self/ns/mnt", O_RDONLY | O_CLOEXEC));
	ns_id(a, sizeof(a));
	step(a[0] == 'm', NULL, "name of the namespace: %s", a);
	call(NULL, unshare(CLONE_FS));
	call(NULL, setns(own, CLONE_NEWNS));
	int root_ok = there(self);
	step(root_ok, "root", "after setns() the disk is still at / (host: MS_MOVE instead of only chroot)");
	if (!root_ok) {
		/* what the host has to do, done here instead */
		call(NULL, chdir("/mnt/vda"));
		call(NULL, mount(".", "/", NULL, MS_MOVE, NULL));
		call(NULL, chroot("."));
		call(NULL, chdir("/"));
		call(NULL, setns(own, CLONE_NEWNS));
		step(there(self), NULL, "after MS_MOVE and setns() the disk is at /");
	}

	/* SetupMountNamespaces */
	call(NULL, mount(NULL, "/", NULL, MS_SHARED | MS_REC, NULL));
	call(NULL, mount(NULL, "/apex", NULL, MS_PRIVATE, NULL));
	call(NULL, mount(NULL, "/linkerconfig", NULL, MS_PRIVATE, NULL));
	mkdir("/mnt/user", 0755); mkdir("/mnt/installer", 0755); mkdir("/mnt/androidwritable", 0755);
	call(NULL, mount("/mnt/user", "/mnt/installer", NULL, MS_BIND | MS_REC, NULL));
	call(NULL, mount("/mnt/user", "/mnt/androidwritable", NULL, MS_BIND | MS_REC, NULL));
	call(NULL, mount(NULL, "/mnt/installer", NULL, MS_SLAVE, NULL));
	call(NULL, mount(NULL, "/mnt/androidwritable", NULL, MS_SLAVE, NULL));
	call(NULL, mount(NULL, "/mnt/installer", NULL, MS_SHARED, NULL));
	call(NULL, mount(NULL, "/mnt/androidwritable", NULL, MS_SHARED, NULL));
	int boot = (int)call(NULL, open("/proc/self/ns/mnt", O_RDONLY | O_CLOEXEC));
	ns_id(a, sizeof(a));
	call(NULL, unshare(CLONE_NEWNS));
	int dflt = (int)call(NULL, open("/proc/self/ns/mnt", O_RDONLY | O_CLOEXEC));
	ns_id(b, sizeof(b));
	step(strcmp(a, b) != 0, NULL, "two namespaces: %s and %s", a, b);
	call(NULL, setns(boot, CLONE_NEWNS));
	ns_id(c, sizeof(c));
	step(!strcmp(a, c), NULL, "back in the first: %s", c);
	call(NULL, mount("/bootstrap-apex", "/apex", NULL, MS_BIND | MS_REC, NULL));

	/* what each side sees: /apex is private, everything else is shared */
	touch("/apex/only-boot");
	call(NULL, mkdir("/mnt/later", 0755));
	call(NULL, mount("tmpfs", "/mnt/later", "tmpfs", 0, NULL));
	touch("/mnt/later/here");
	call(NULL, setns(dflt, CLONE_NEWNS));
	step(there(self), NULL, "in the second namespace the disk is at /");
	step(!there("/apex/only-boot") && there("/bootstrap-apex/only-boot"), NULL,
	     "/apex is separate, /bootstrap-apex shows the first set");
	step(there("/mnt/later/here"), NULL, "later mounts appear in both");
	touch("/apex/only-default");
	call(NULL, setns(boot, CLONE_NEWNS));
	step(there("/apex/only-boot") && !there("/apex/only-default"), NULL, "/apex in the first namespace is unchanged");

	/* services: fork, setns, exec */
	int r = child_in(dflt, "/apex/only-default", self);
	step(r == 0, NULL, "a service in the second namespace sees its /apex (status %d)", r);
	r = child_in(boot, "/apex/only-boot", self);
	step(r == 0, NULL, "a service in the first namespace sees its /apex (status %d)", r);

	/* clone with a namespace of its own: "namespace mnt" in a service */
	int st = 0;
	long p = syscall(SYS_clone, CLONE_NEWNS | SIGCHLD, NULL, NULL, NULL, NULL);
	if (!p) {
		char d[64];
		ns_id(d, sizeof(d));
		_exit(strcmp(d, a) ? 0 : 4);
	}
	if (step(p > 0, "clone-ns", "clone(CLONE_NEWNS | SIGCHLD) = %ld", p)) {
		waitpid((pid_t)p, &st, 0);
		step(WIFEXITED(st) && !WEXITSTATUS(st), NULL, "the child has a namespace of its own (%#x)", st);
	}
	close(pip[1]);
	pthread_join(th, NULL);
	return sc_end();
}
