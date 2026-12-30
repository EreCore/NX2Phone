/* SPDX-License-Identifier: GPL-2.0-or-later
 * mremap() to an address of the caller's choice, as the bionic linker uses it
 * for its table of control flow checks, and the ways it has to refuse.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

static int bad;
#define CHECK(x) do { if (!(x)) { printf("ERROR line %d: %s (errno %d %s)\n", __LINE__, #x, errno, strerror(errno)); bad++; } } while (0)
#define RW (PROT_READ | PROT_WRITE)
#define ANON (MAP_PRIVATE | MAP_ANONYMOUS)

/* can the kernel read a byte there? */
static int there(const void *p)
{
	int fd = open("/dev/null", O_WRONLY), pp[2];
	close(fd);
	if (pipe(pp))
		return -1;
	int r = write(pp[1], p, 1) == 1;
	close(pp[0]);
	close(pp[1]);
	return r;
}

/* The list of exit handlers of bionic: one page of it changes its rights and
 * gets them back, then the whole is moved to twice the size. */
static int joined(void)
{
	const long n = 8, page = 4096;
	char *a = mmap(NULL, (size_t)(n * page), PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (a == MAP_FAILED)
		return 1;
	for (long i = 0; i < n; i++)
		a[i * page] = (char)(i + 1);
	int r = mprotect(a, (size_t)(n * page), PROT_READ);
	for (long i = 0; i < n; i += 3)
		r |= mprotect(a + i * page, (size_t)page, PROT_READ | PROT_WRITE);
	/* different rights: refused as by Linux */
	r |= mremap(a, (size_t)(n * page), (size_t)(2 * n * page), MREMAP_MAYMOVE) != MAP_FAILED;
	r |= mprotect(a, (size_t)(n * page), PROT_READ | PROT_WRITE);
	char *b = mremap(a, (size_t)(n * page), (size_t)(2 * n * page), MREMAP_MAYMOVE);
	if (r || b == MAP_FAILED) {
		printf("ERROR joined areas: %d, %s\n", r, b == MAP_FAILED ? strerror(errno) : "");
		return 1;
	}
	for (long i = 0; i < 2 * n; i++)
		if (b[i * page] != (i < n ? (char)(i + 1) : 0)) {
			printf("ERROR page %ld after the move\n", i);
			return 1;
		}
	b[2 * n * page - 1] = 1;
	return munmap(b, (size_t)(2 * n * page));
}

int main(void)
{
	const size_t P = 65536;
	/* the linker's way: a huge reservation, a page of it readable, another moved over it */
	char *shadow = mmap(NULL, 1ul << 31, PROT_NONE, ANON | MAP_NORESERVE, -1, 0);
	CHECK(shadow != MAP_FAILED);
	char *at = shadow + (512ul << 20);
	for (int round = 0; round < 3; round++) {
		char *tmp = mmap(NULL, P, RW, ANON, -1, 0);
		CHECK(tmp != MAP_FAILED);
		CHECK(!mprotect(at, P, PROT_READ));
		memcpy(tmp, at, P);
		CHECK(tmp[7] == (round ? round : 0));
		tmp[7] = (char)(round + 1);
		CHECK(!mprotect(tmp, P, PROT_READ));
		CHECK(mremap(tmp, P, P, MREMAP_MAYMOVE | MREMAP_FIXED, at) == at);
		CHECK(at[7] == round + 1 && !at[8] && at[P - 1] == 0);
		CHECK(!there(tmp));
	}
	/* over memory of its own; what was there is gone */
	char *a = mmap(NULL, 2 * P, RW, ANON, -1, 0), *b = mmap(NULL, 4 * P, RW, ANON, -1, 0);
	memset(a, 1, 2 * P);
	memset(b, 2, 4 * P);
	CHECK(mremap(a, 2 * P, 2 * P, MREMAP_MAYMOVE | MREMAP_FIXED, b + P) == b + P);
	CHECK(b[P - 1] == 2 && b[P] == 1 && b[3 * P - 1] == 1 && b[3 * P] == 2 && !there(a));
	/* grows and moves */
	a = mmap(NULL, P, RW, ANON, -1, 0);
	memset(a, 3, P);
	char *c = mremap(a, P, 3 * P, MREMAP_MAYMOVE);
	CHECK(c != MAP_FAILED && c[0] == 3 && c[P - 1] == 3 && !c[P] && !c[3 * P - 1]);
	c[2 * P] = 4;
	/* the old range stays, empty */
	char *d = mremap(c, 3 * P, 3 * P, MREMAP_MAYMOVE | 4 /* DONTUNMAP */, NULL);
	CHECK(d != MAP_FAILED && d != c && d[0] == 3 && d[2 * P] == 4 && !c[0] && !c[2 * P]);
	c[0] = 9;
	CHECK(d[0] == 3);
	/* refused */
	errno = 0;
	CHECK(mremap(d, P, P, MREMAP_FIXED, b) == MAP_FAILED && errno == EINVAL);
	CHECK(mremap(d, 3 * P, 3 * P, MREMAP_MAYMOVE | MREMAP_FIXED, d + P) == MAP_FAILED && errno == EINVAL);
	CHECK(mremap(d + 1, P, P, MREMAP_MAYMOVE) == MAP_FAILED && errno == EINVAL);
	CHECK(mremap(d, P, 0, MREMAP_MAYMOVE) == MAP_FAILED && errno == EINVAL);
	munmap(shadow, 1ul << 31);
	bad += joined();
	printf("mremap: %d wrong\n", bad);
	return bad ? 1 : 0;
}
