/* SPDX-License-Identifier: GPL-2.0-or-later
 * The kernel's names for open files, folders and mappings. They come out of
 * its own memory; a check meant for the guest's pointers once made "xxxx" of
 * all of them, and the bionic linker no longer found its configuration.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int bad;
static void same(const char *what, const char *is, const char *want)
{
	int ok = is && !strcmp(is, want);
	printf("%s %s: \"%s\"%s%s\n", ok ? "ok    " : "ERROR", what, is ? is : "-", ok ? "" : " , expected ", ok ? "" : want);
	bad += !ok;
}

static const char *of_fd(int fd)
{
	static char b[PATH_MAX];
	char p[40];
	snprintf(p, sizeof(p), "/proc/self/fd/%d", fd);
	ssize_t n = readlink(p, b, sizeof(b) - 1);
	b[n > 0 ? n : 0] = 0;
	return b;
}

extern char **environ;

/* The program file of another process, while it lives and after its end. */
static void of_child(void)
{
	char name[40], b[PATH_MAX] = "";
	char *args[] = { "pointer_paths", "wait", NULL };
	posix_spawn_file_actions_t fa;
	int in[2], out[2], pid = 0, status = 0;
	if (pipe2(in, O_CLOEXEC) || pipe2(out, O_CLOEXEC)) {
		same("pipe2", strerror(errno), "");
		return;
	}
	posix_spawn_file_actions_init(&fa);
	posix_spawn_file_actions_adddup2(&fa, in[0], 0);
	posix_spawn_file_actions_adddup2(&fa, out[1], 1);
	int r = posix_spawn(&pid, "/usr/bin/pointer_paths", &fa, NULL, args, environ);
	posix_spawn_file_actions_destroy(&fa);
	same("posix_spawn", r ? strerror(r) : "", "");
	close(in[0]);
	close(out[1]);
	if (!r) {
		char c;
		same("child ready", read(out[0], &c, 1) == 1 ? "yes" : "no", "yes");
		snprintf(name, sizeof(name), "/proc/%d/exe", pid);
		ssize_t n = readlink(name, b, sizeof(b) - 1);
		b[n > 0 ? n : 0] = 0;
		same("exe of the child", b, "/usr/bin/pointer_paths");
	}
	close(in[1]);
	close(out[0]);
	if (!r) {
		same("waitpid", waitpid(pid, &status, 0) == pid && status == 0 ? "" : "different", "");
		same("exe after the end", readlink(name, b, sizeof(b)) < 0 && errno == ENOENT ? "ENOENT" : "da", "ENOENT");
	}
	same("exe without a process", readlink("/proc/99999999/exe", b, sizeof(b)) < 0 && errno == ENOENT ? "ENOENT" : "there", "ENOENT");
}

int main(int argc, char **argv)
{
	if (argc > 1 && !strcmp(argv[1], "wait")) {
		char c;
		return write(1, "x", 1) == 1 && read(0, &c, 1) == 0 ? 0 : 1;
	}
	char b[PATH_MAX], line[1000];
	mkdir("/tmp/a long folder name with spaces", 0755);
	int fd = open("/tmp/a long folder name with spaces/file.txt", O_RDWR | O_CREAT, 0600);
	same("fd", of_fd(fd), "/tmp/a long folder name with spaces/file.txt");
	same("O_PATH", of_fd(open("/usr/bin", O_PATH)), "/usr/bin");
	same("realpath", realpath("/tmp/../usr/./bin", b), "/usr/bin");
	same("chdir", chdir("/tmp/a long folder name with spaces") ? "" : getcwd(b, sizeof(b)), "/tmp/a long folder name with spaces");
	same("exe", realpath("/proc/self/exe", b), "/usr/bin/pointer_paths");
	snprintf(line, sizeof(line), "/proc/%d/exe", getpid());
	same("exe with a number", realpath(line, b), "/usr/bin/pointer_paths");
	of_child();
	/* and what else is made of the kernel's own strings */
	FILE *f = fopen("/proc/self/mountinfo", "r");
	int tmp = 0, x = 0;
	while (f && fgets(line, sizeof(line), f)) {
		tmp |= strstr(line, " /tmp ") != NULL;
		x |= strstr(line, "xxx") != NULL;
	}
	same("mountinfo", tmp && !x ? "there" : "missing", "there");
	unlink("file.txt");
	same("deleted", of_fd(fd), "/tmp/a long folder name with spaces/file.txt (deleted)");
	printf("%d wrong\n", bad);
	return bad ? 1 : 0;
}
