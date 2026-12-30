/* SPDX-License-Identifier: GPL-2.0-or-later
 * A file that grows while it is mapped, and is mapped further on. What is
 * written through the mappings from before belongs to the file as well:
 * dex2oat adds to a vdex and writes its header last, through the first
 * mapping; SQLite does so with the index of its log, for every connection.
 * The object moved, and that went to the old copy. Same results on Linux.
 * Project maintainer: EreCore (Dean Schroeder) */
#define _GNU_SOURCE
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

static int bad;
#define T(ok, ...) do { int ok_ = !!(ok); bad += !ok_; printf(ok_ ? "ok   " : "FAIL "); printf(__VA_ARGS__); puts(""); fflush(stdout); } while (0)
#define MIB (1UL << 20)
#define KIB 1024UL

static char *map(int fd, size_t len, off_t off)
{
	char *p = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, off);
	if (p == MAP_FAILED) {
		perror("mmap");
		exit(2);
	}
	return p;
}

static int file(const char *name)
{
	int fd = open(name, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	if (fd < 0) {
		perror(name);
		exit(2);
	}
	unlink(name);
	return fd;
}

static int holds(int fd, off_t at, const char *want, size_t n)
{
	char b[64];
	return pread(fd, b, n, at) == (ssize_t)n && !memcmp(b, want, n);
}

static int all(const char *p, char c, size_t n) { return p[0] == c && !memcmp(p, p + 1, n - 1); }

/* dex2oat: the data, more behind it, and the header at the end */
static void vdex(void)
{
	const size_t first = 20 * MIB, more = 300 * KIB;
	int fd = file("shmgrow.1");
	T(!ftruncate(fd, first), "a file of 20 MiB");
	char *a = map(fd, first, 0);
	memset(a + 72, 'd', first - 72);
	T(!ftruncate(fd, first + more), "it grows");
	char *b = map(fd, more, first);
	memset(b, 't', more);
	T(!msync(a, first, MS_SYNC) && !msync(b, more, MS_SYNC), "both are written back");
	memcpy(a, "vdex027", 8);
	T(!msync(a, 4096, MS_SYNC), "the header comes last");
	T(holds(fd, 0, "vdex027", 8), "the file has the header");
	T(holds(fd, 72, "dddddddd", 8) && holds(fd, first - 8, "ddddddddtttttttt", 16) && holds(fd, first + more - 8, "tttttttt", 8),
	  "and all of the rest");
	/* a private copy of it, across both */
	char *p = mmap(NULL, 2 * MIB, PROT_READ, MAP_PRIVATE, fd, first - MIB);
	T(p != MAP_FAILED && all(p, 'd', MIB) && all(p + MIB, 't', more), "a private mapping has both");
	memcpy(a + 8, "again", 5);
	munmap(b, more);
	munmap(a, first);
	T(holds(fd, 0, "vdex027\0again", 13) && holds(fd, first, "tttttttt", 8), "nothing is lost with the last mapping");
	if (p != MAP_FAILED)
		munmap(p, 2 * MIB);
	close(fd);
}

/* SQLite: the index in regions of 32 KiB, mapped one by one by two connections */
static void index_of_the_log(void)
{
	enum { REGIONS = 14 };
	const size_t region = 32 * KIB;
	int one = file("shmgrow.2");
	char link[32], *a[REGIONS], *b[REGIONS];
	snprintf(link, sizeof(link), "/proc/self/fd/%d", one);
	int two = open(link, O_RDWR | O_CLOEXEC);
	int same = 1;
	for (int i = 0; i < REGIONS; i++) {
		same &= !ftruncate(one, (off_t)((i + 1) * region));
		a[i] = map(one, region, (off_t)(i * region));
		a[i][0] = (char)('a' + i);
	}
	for (int i = 0; i < REGIONS; i++) {     /* the second one comes when it has grown */
		b[i] = map(two, region, (off_t)(i * region));
		same &= b[i][0] == 'a' + i;
	}
	T(same, "a second connection sees every region of the first");
	for (int i = 0; i < REGIONS; i++) {
		a[i][100] = (char)('A' + i);
		b[i][200] = (char)('0' + i);
		same &= b[i][100] == 'A' + i && a[i][200] == '0' + i;
	}
	T(same, "and what either writes later");
	for (int i = 0; i < REGIONS; i++) {
		munmap(a[i], region);
		munmap(b[REGIONS - 1 - i], region);
	}
	for (int i = 0; i < REGIONS; i++) {
		char c[2] = { (char)('a' + i), 0 };
		same &= holds(one, (off_t)(i * region), c, 1);
	}
	T(same, "the file has all regions");
	close(one);
	close(two);
}

/* dex2oat's swap: room in steps of 16 MiB, all in use to the end */
static void swap(void)
{
	enum { STEPS = 5 };
	const size_t step = 16 * MIB;
	int fd = file("shmgrow.3"), good = 1;
	char *a[STEPS];
	for (int i = 0; i < STEPS; i++) {
		good &= !ftruncate(fd, (off_t)((i + 1) * step));
		a[i] = map(fd, step, (off_t)(i * step));
		memset(a[i], 'a' + i, step);
	}
	for (int i = 0; i < STEPS; i++)
		good &= all(a[i], (char)('a' + i), step);
	T(good, "five steps of 16 MiB keep what is in them");
	for (int i = 0; i < STEPS; i++)
		munmap(a[i], step);
	close(fd);
}

/* from the beginning again, larger: a pool that is resized */
static void whole(void)
{
	int fd = file("shmgrow.4");
	T(!ftruncate(fd, MIB), "a pool of 1 MiB");
	char *a = map(fd, MIB, 0);
	memset(a, 'p', MIB);
	T(!ftruncate(fd, 5 * MIB) && pwrite(fd, "written", 7, 4 * MIB) == 7, "resized to 5 MiB, with something in it");
	char *w = map(fd, 5 * MIB, 0);
	T(all(w, 'p', MIB) && !w[MIB] && !memcmp(w + 4 * MIB, "written", 7), "the new mapping has the old contents and the new");
	munmap(a, MIB);
	memcpy(w, "new", 3);
	munmap(w, 5 * MIB);
	T(holds(fd, 0, "newppp", 6) && holds(fd, 4 * MIB, "written", 7), "and so has the file");
	close(fd);
}

int main(void)
{
	if (access(".", W_OK) && chdir("/tmp"))   /* stage 1 starts it in a root that is read-only */
		return 3;
	vdex();
	index_of_the_log();
	swap();
	whole();
	printf("%s\n", bad ? "FAILED" : "all good");
	return bad ? 1 : 0;
}
