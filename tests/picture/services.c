/* SPDX-License-Identifier: GPL-2.0-or-later
 * The phone system's own service manager, our allocator and our composer, on
 * our binder: starts them in the order of os/init/nx2phone-picture.rc, without
 * init, and looks whether they stay.
 * Project maintainer: EreCore (Dean Schroeder)
 *   services [seconds] [further program ...]
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static struct { const char *path; pid_t pid; int status, gone; } run[8];
static int count;

/* Until logd runs, the programs talk to nobody: read what they send to it.
 * id (1 byte), thread (2), time (8), priority (1), tag, text. */
static void *log_reader(void *arg)
{
	int s = *(int *)arg;
	char b[5000];
	for (ssize_t n; (n = recv(s, b, sizeof(b) - 1, 0)) > 0;) {
		b[n] = 0;
		if (n < 13 || b[0] == 2 /* events: binary */)
			continue;
		const char *tag = b + 12, *text = tag + strlen(tag) + 1;
		if (text < b + n)
			printf("LOG %c %s: %s\n", "??VDIWEF"[b[11] & 7], tag, text);
	}
	return NULL;
}

static int say(const char *what, int r)
{
	printf("%s: %s\n", what, r < 0 ? strerror(errno) : "ok");
	return r;
}

/* as init does it: the whole policy in one write; it stays permissive */
static void policy(const char *path)
{
	struct stat st;
	int in = open(path, O_RDONLY), out = open("/sys/fs/selinux/load", O_RDWR);
	char *b = in < 0 || fstat(in, &st) ? NULL : malloc((size_t)st.st_size);
	ssize_t n = b ? read(in, b, (size_t)st.st_size) : -1;
	if (n > 0)
		n = write(out, b, (size_t)n);
	say("policy", n > 0 ? 0 : -1);
	free(b);
	close(in);
	close(out);
}

static void start(const char *path)
{
	pid_t p = fork();
	if (!p) {
		char *const argv[] = { (char *)path, NULL };
		char *const envp[] = { "PATH=/system/bin:/vendor/bin", "ANDROID_ROOT=/system", "ANDROID_DATA=/data", "ANDROID_ART_ROOT=/apex/com.android.art",
				       "ANDROID_I18N_ROOT=/apex/com.android.i18n", "ANDROID_TZDATA_ROOT=/apex/com.android.tzdata", NULL };
		execve(path, argv, envp);
		printf("execve %s: %s\n", path, strerror(errno));
		_exit(127);
	}
	run[count].path = path;
	run[count++].pid = p;
	printf("started: %s, pid %d\n", path, p);
}

static void look(void)
{
	int st;
	for (int i = 0; i < count; i++)
		if (!run[i].gone && waitpid(run[i].pid, &st, WNOHANG) == run[i].pid) {
			run[i].gone = 1;
			run[i].status = st;
			printf("ended: %s, %s %d\n", run[i].path, WIFSIGNALED(st) ? "signal" : "status", WIFSIGNALED(st) ? WTERMSIG(st) : WEXITSTATUS(st));
		}
}

int main(int argc, char **argv)
{
	int seconds = argc > 1 ? atoi(argv[1]) : 4;
	setvbuf(stdout, NULL, _IOLBF, 0);
	say("selinuxfs", mount("selinuxfs", "/sys/fs/selinux", "selinuxfs", 0, NULL));
	policy("/vendor/etc/selinux/precompiled_sepolicy");
	mkdir("/dev/binderfs", 0755);
	say("binderfs", mount("binder", "/dev/binderfs", "binder", 0, "stats=global"));
	say("binder", symlink("/dev/binderfs/binder", "/dev/binder"));
	symlink("/dev/binderfs/hwbinder", "/dev/hwbinder");
	symlink("/dev/binderfs/vndbinder", "/dev/vndbinder");
	chmod("/dev/binderfs/binder", 0666);
	static int sock;
	struct sockaddr_un a = { .sun_family = AF_UNIX, .sun_path = "/dev/socket/logdw" };
	pthread_t reader;
	mkdir("/dev/socket", 0755);
	sock = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	say("logdw", bind(sock, (struct sockaddr *)&a, sizeof(a)));
	chmod(a.sun_path, 0666);
	pthread_create(&reader, NULL, log_reader, &sock);
	start("/system/bin/servicemanager");
	usleep(400000);
	look();
	start("/vendor/bin/hw/vendor.nx2.graphics.allocator-service");
	start("/vendor/bin/hw/vendor.nx2.graphics.composer-service");
	usleep(700000);
	look();
	for (int i = 2; i < argc; i++)
		start(argv[i]);
	for (int i = 0; i < seconds * 10; i++) {
		usleep(100000);
		look();
	}
	int f = open("/dev/binderfs/binder_logs/state", O_RDONLY);
	char b[3000];
	ssize_t n = f < 0 ? 0 : read(f, b, sizeof(b) - 1);
	b[n > 0 ? n : 0] = 0;
	printf("---- binder_logs/state\n%s\n----\n", b);
	int bad = 0;
	for (int i = 0; i < count; i++)
		bad += run[i].gone;
	printf("%d of %d still run\n", count - bad, count);
	for (int i = 0; i < count; i++)
		if (!run[i].gone)
			kill(run[i].pid, SIGKILL);
	while (wait(NULL) > 0)
		;
	return bad ? 1 : 0;
}
