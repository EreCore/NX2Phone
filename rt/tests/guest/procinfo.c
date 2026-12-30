/* SPDX-License-Identifier: GPL-2.0-or-later
 * What a program learns of processes and of its memory: the arguments of
 * itself, of a child and of a process that is gone (/proc/<pid>/cmdline), as
 * they are in memory now, and msync() as a question for free memory. The Java
 * runtime ends itself without the first and finds no place for its heap
 * without the second.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <sched.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

static int bad;
#define CHECK(c) do { if (!(c)) { printf("FAIL %d: %s (errno %d)\n", __LINE__, #c, errno); bad++; } } while (0)

static ssize_t arguments(const char *who, char *b, size_t n)
{
	char p[64];
	snprintf(p, sizeof(p), "/proc/%s/cmdline", who);
	int fd = open(p, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return -errno;
	ssize_t r = read(fd, b, n);
	close(fd);
	return r;
}

int main(int argc, char **argv)
{
	char b[4096], who[24];
	if (argc == 4 && !strcmp(argv[1], "kind")) {   /* the child: says that it is there, waits for its end */
		if (write(1, "x", 1) != 1)
			return 1;
		pause();
		return 0;
	}
	/* Native game worker pools consult both procfs and sysfs. */
	cpu_set_t cpus;
	CPU_ZERO(&cpus);
	CHECK(!sched_getaffinity(0, sizeof(cpus), &cpus));
	int cores = CPU_COUNT(&cpus), found = 0;
	CHECK(cores > 0);
	FILE *cpu = fopen("/proc/cpuinfo", "r");
	CHECK(cpu);
	if (cpu) {
		while (fgets(b, sizeof(b), cpu))
			if (!strncmp(b, "processor", 9))
				found++;
		fclose(cpu);
	}
	CHECK(found == cores);
	const char *paths[] = { "online", "present", "possible" };
	for (int k = 0; k < 3; k++) {
		snprintf(b, sizeof(b), "/sys/devices/system/cpu/%s", paths[k]);
		cpu = fopen(b, "r");
		CHECK(cpu);
		if (cpu) {
			int last = 0;
			CHECK(fgets(b, sizeof(b), cpu) && b[0] == '0');
			if (cores > 1)
				CHECK(sscanf(b, "0-%d", &last) == 1);
			CHECK(last + 1 == cores);
			fclose(cpu);
		}
	}
	/* itself, by three names, and after the name was written over */
	size_t all = 0;
	for (int i = 0; i < argc; i++)
		all += strlen(argv[i]) + 1;
	CHECK(arguments("self", b, sizeof(b)) == (ssize_t)all && !strcmp(b, argv[0]));
	CHECK(arguments("thread-self", b, sizeof(b)) == (ssize_t)all && !strcmp(b, argv[0]));
	snprintf(who, sizeof(who), "%d", getpid());
	argv[0][0] = '#';
	CHECK(arguments(who, b, sizeof(b)) == (ssize_t)all && b[0] == '#');
	argv[0][0] = '/';

	/* a child with arguments of its own */
	int up[2];
	CHECK(!pipe(up));
	pid_t c = fork();
	if (!c) {
		dup2(up[1], 1);
		close(up[0]);
		close(up[1]);
		execl("/proc/self/exe", "one name", "kind", "", "two words", (char *)NULL);
		_exit(127);
	}
	close(up[1]);
	CHECK(read(up[0], b, 1) == 1);
	snprintf(who, sizeof(who), "%d", c);
	static const char want[] = "one name\0kind\0\0two words";
	memset(b, 1, sizeof(b));
	CHECK(arguments(who, b, sizeof(b)) == (ssize_t)sizeof(want) && !memcmp(b, want, sizeof(want)));
	int st = 0;
	CHECK(!kill(c, 9) && waitpid(c, &st, 0) == c);
	CHECK(arguments(who, b, sizeof(b)) < 0);          /* gone */
	CHECK(arguments("999999", b, sizeof(b)) < 0);

	/* memory: three pages, the middle one given back */
	const size_t pg = 4096;
	char *m = mmap(NULL, 3 * pg, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	CHECK(m != MAP_FAILED && !msync(m, 3 * pg, MS_ASYNC) && !msync(m, 3 * pg, 0) && !msync(m, 3 * pg, MS_SYNC));
	CHECK(!munmap(m + pg, pg));
	errno = 0;
	CHECK(msync(m, 3 * pg, 0) == -1 && errno == ENOMEM);
	errno = 0;
	CHECK(msync(m + pg, pg, 0) == -1 && errno == ENOMEM);
	CHECK(!msync(m, pg, 0) && !msync(m + 2 * pg, pg, 0) && !msync(m + pg, 0, 0));
	errno = 0;
	CHECK(msync(m + 1, pg, 0) == -1 && errno == EINVAL);
	errno = 0;
	CHECK(msync(m, pg, MS_ASYNC | MS_SYNC) == -1 && errno == EINVAL);
	errno = 0;
	CHECK(msync(m, pg, 64) == -1 && errno == EINVAL);
	errno = 0;
	CHECK(msync((void *)-(long)pg, 2 * pg, 0) == -1 && errno == ENOMEM);
	CHECK(!munmap(m, pg) && !munmap(m + 2 * pg, pg));
	/* reserved memory is there, code and stack are too */
	char *r = mmap(NULL, 1 << 20, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
	CHECK(r != MAP_FAILED && !msync(r, 1 << 20, 0) && !munmap(r, 1 << 20));
	CHECK(!msync((void *)((unsigned long)main & -pg), pg, 0) && !msync((void *)((unsigned long)&m & -pg), pg, 0));
	/* a shared file is written back */
	int fd = open("/tmp/procinfo", O_RDWR | O_CREAT | O_TRUNC, 0600);
	CHECK(fd >= 0 && !ftruncate(fd, (off_t)pg));
	char *s = mmap(NULL, pg, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	CHECK(s != MAP_FAILED);
	strcpy(s, "was written");
	CHECK(!msync(s, pg, MS_SYNC) && pread(fd, b, 12, 0) == 12 && !strcmp(b, "was written"));
	munmap(s, pg);
	close(fd);
	unlink("/tmp/procinfo");
	printf("procinfo: %s\n", bad ? "ERROR" : "ok");
	return bad != 0;
}
