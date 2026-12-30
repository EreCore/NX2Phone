/* SPDX-License-Identifier: GPL-2.0-or-later
 * Guest program: compares the mounted disk with the table that tools/disk/disk.py wrote
 * for it - every file with its contents, owner, mode, time, SELinux label and capabilities.
 * Project maintainer: EreCore (Dean Schroeder)
 *
 *   check_disk <contents.tsv> [folder to mount the root on, default /mnt]
 *
 * /dev, /proc, /sys, /tmp and /run have other file systems on top of them by the time a guest
 * runs. A bind mount of the root alone shows the folders of the disk below them.
 */
#define _GNU_SOURCE
#include <arm_neon.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/xattr.h>
#include <time.h>
#include <unistd.h>

enum { PATH, KIND, MODE, UID, GID, SIZE, MTIME, SELINUX, CAPABILITY, XATTR, TARGET, SHA256, COLUMNS };

struct row {
	char *f[COLUMNS];
	char *path;       /* the path with escapes resolved */
	int seen;
};

static struct row *rows;
static size_t n_rows;
static unsigned long errors;

static void fail(const char *path, const char *what, const char *actual, const char *expected)
{
	if (errors++ < 40)
		printf("FAIL %s: %s is '%s', expected '%s'\n", path, what, actual, expected);
}

/* --- SHA-256 with the instructions of the CPU --- */

static const uint32_t K[64] = {
	0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01,
	0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
	0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
	0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
	0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08,
	0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
	0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

struct sha {
	uint32x4_t ab, cd;
	uint64_t n;
	uint8_t rest[64];
};

static void sha_start(struct sha *s)
{
	static const uint32_t h[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
	s->ab = vld1q_u32(h);
	s->cd = vld1q_u32(h + 4);
	s->n = 0;
}

static void sha_block(struct sha *s, const uint8_t *p, size_t n)
{
	for (; n; n--, p += 64) {
		uint32x4_t w[4], a = s->ab, c = s->cd;
		for (int i = 0; i < 4; i++)
			w[i] = vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(p + 16 * i)));
		for (int i = 0; i < 16; i++) {
			uint32x4_t k = vaddq_u32(w[i & 3], vld1q_u32(K + 4 * i)), t = a;
			if (i < 12)
				w[i & 3] = vsha256su1q_u32(vsha256su0q_u32(w[i & 3], w[(i + 1) & 3]), w[(i + 2) & 3], w[(i + 3) & 3]);
			a = vsha256hq_u32(a, c, k);
			c = vsha256h2q_u32(c, t, k);
		}
		s->ab = vaddq_u32(s->ab, a);
		s->cd = vaddq_u32(s->cd, c);
	}
}

static void sha_more(struct sha *s, const uint8_t *p, size_t n)
{
	size_t have = s->n % 64;
	s->n += n;
	if (have) {
		size_t m = 64 - have < n ? 64 - have : n;
		memcpy(s->rest + have, p, m);
		if (have + m < 64)
			return;
		sha_block(s, s->rest, 1);
		p += m;
		n -= m;
	}
	sha_block(s, p, n / 64);
	memcpy(s->rest, p + (n & ~(size_t)63), n % 64);
}

static void sha_end(struct sha *s, char out[65])
{
	uint64_t bits = __builtin_bswap64(s->n * 8);
	uint8_t f[72] = { 0x80 }, h[32];
	size_t have = s->n % 64;
	sha_more(s, f, (have < 56 ? 56 : 120) - have);
	sha_more(s, (uint8_t *)&bits, 8);
	vst1q_u8(h, vrev32q_u8(vreinterpretq_u8_u32(s->ab)));
	vst1q_u8(h + 16, vrev32q_u8(vreinterpretq_u8_u32(s->cd)));
	for (int i = 0; i < 32; i++)
		sprintf(out + 2 * i, "%02x", h[i]);
}

/* --- the table --- */

/* \xNN back to a byte, in place */
static char *raw(char *s)
{
	char *z = s, *a = s;
	while (*a) {
		unsigned v;
		if (a[0] == '\\' && a[1] == 'x' && sscanf(a + 2, "%2x", &v) == 1) {
			*z++ = (char)v;
			a += 4;
		} else {
			*z++ = *a++;
		}
	}
	*z = 0;
	return s;
}

static int compare(const void *a, const void *b)
{
	return strcmp(((const struct row *)a)->path, ((const struct row *)b)->path);
}

static int read_table(const char *path)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	struct stat st;
	if (fd < 0 || fstat(fd, &st)) {
		printf("FAIL table %s: %s\n", path, strerror(errno));
		return -1;
	}
	char *b = malloc((size_t)st.st_size + 1);
	for (off_t done = 0; b && done < st.st_size;) {
		ssize_t n = read(fd, b + done, (size_t)(st.st_size - done));
		if (n <= 0) {
			printf("FAIL table %s: read: %s\n", path, n ? strerror(errno) : "short");
			return -1;
		}
		done += n;
	}
	close(fd);
	if (!b)
		return -1;
	b[st.st_size] = 0;
	size_t room = 0;
	int nr = 0;
	for (char *z = b, *next; z && *z; z = next) {
		next = strchr(z, '\n');
		if (next)
			*next++ = 0;
		if (!nr++)
			continue;   /* the names of the columns */
		if (n_rows == room) {
			room = room ? room * 2 : 1024;
			rows = realloc(rows, room * sizeof(*rows));
			if (!rows)
				return -1;
		}
		struct row *e = &rows[n_rows++];
		memset(e, 0, sizeof(*e));
		for (int i = 0; i < COLUMNS; i++) {
			e->f[i] = z;
			if (!z) {
				printf("FAIL table line %d has only %d columns\n", nr, i);
				return -1;
			}
			z = strchr(z, '\t');
			if (z)
				*z++ = 0;
		}
		e->path = raw(strdup(e->f[PATH]));
	}
	qsort(rows, n_rows, sizeof(*rows), compare);
	return n_rows ? 0 : -1;
}

/* --- the disk --- */

static uint64_t bytes;

static void contents(const char *real, const struct row *z)
{
	static uint8_t buffer[1 << 18];
	int fd = open(real, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (fd < 0) {
		fail(z->path, "open", strerror(errno), "readable");
		return;
	}
	struct sha s;
	char hex[65];
	ssize_t n;
	sha_start(&s);
	while ((n = read(fd, buffer, sizeof(buffer))) > 0)
		sha_more(&s, buffer, (size_t)n);
	if (n < 0)
		fail(z->path, "read", strerror(errno), "readable");
	close(fd);
	bytes += s.n;
	sha_end(&s, hex);
	if (strcmp(hex, z->f[SHA256]))
		fail(z->path, "sha256", hex, z->f[SHA256]);
}

static void attribute(const char *real, const struct row *z)
{
	char value[512], hex[1025] = "", list[1024];
	ssize_t n = lgetxattr(real, "security.selinux", value, sizeof(value) - 1);
	value[n > 0 ? n : 0] = 0;
	if (strcmp(value, z->f[SELINUX]))
		fail(z->path, "label", n < 0 ? strerror(errno) : value, z->f[SELINUX]);
	n = lgetxattr(real, "security.capability", value, sizeof(value));
	for (ssize_t i = 0; i < n; i++)
		sprintf(hex + 2 * i, "%02x", (unsigned char)value[i]);
	if (strcmp(hex, z->f[CAPABILITY]))
		fail(z->path, "capability", hex, z->f[CAPABILITY]);
	/* nothing beyond these two may be there unless the table names it */
	n = llistxattr(real, list, sizeof(list));
	if (n < 0)
		fail(z->path, "llistxattr", strerror(errno), "a list");
	for (char *p = list; n > 0 && p < list + n; p += strlen(p) + 1) {
		if (strcmp(p, "security.selinux") && strcmp(p, "security.capability") && !strstr(z->f[XATTR], p))
			fail(z->path, "attribute", p, "none");
	}
}

static void one(const char *real, const char *path)
{
	struct row wanted = { .path = (char *)path }, *z = bsearch(&wanted, rows, n_rows, sizeof(*rows), compare);
	struct stat st;
	char t[4200];
	if (lstat(real, &st)) {
		fail(path, "lstat", strerror(errno), "there");
		return;
	}
	if (!z) {
		fail(path, "file", "on the disk", "not in the table");
		return;
	}
	z->seen = 1;
	char type = S_ISREG(st.st_mode) ? 'f' : S_ISDIR(st.st_mode) ? 'd' : S_ISLNK(st.st_mode) ? 'l' : S_ISCHR(st.st_mode) ? 'c' : 'b';
	if (type != z->f[KIND][0])
		fail(path, "kind", (char[]){ type, 0 }, z->f[KIND]);
	snprintf(t, sizeof(t), "%04o %u %u", st.st_mode & 07777, st.st_uid, st.st_gid);
	char expected[64];
	snprintf(expected, sizeof(expected), "%s %s %s", z->f[MODE], z->f[UID], z->f[GID]);
	if (strcmp(t, expected))
		fail(path, "mode, uid, gid", t, expected);
	snprintf(t, sizeof(t), st.st_mtim.tv_nsec ? "%lld.%09ld" : "%lld", (long long)st.st_mtim.tv_sec, st.st_mtim.tv_nsec);
	if (strcmp(t, z->f[MTIME]))
		fail(path, "mtime", t, z->f[MTIME]);
	if (type == 'f' || type == 'l') {
		snprintf(t, sizeof(t), "%lld", (long long)st.st_size);
		if (strcmp(t, z->f[SIZE]))
			fail(path, "size", t, z->f[SIZE]);
	}
	attribute(real, z);
	if (type == 'l') {
		ssize_t n = readlink(real, t, sizeof(t) - 1);
		t[n > 0 ? n : 0] = 0;
		char *target = raw(strdup(z->f[TARGET]));
		if (strcmp(t, target))
			fail(path, "link", n < 0 ? strerror(errno) : t, target);
		free(target);
	} else if (type == 'f') {
		contents(real, z);
	}
}

static void folder(const char *root, const char *path)
{
	char real[4200], kind[4200];
	snprintf(real, sizeof(real), "%s%s", root, path);
	DIR *d = opendir(real);
	if (!d) {
		fail(path, "opendir", strerror(errno), "readable");
		return;
	}
	for (;;) {
		errno = 0;
		struct dirent *e = readdir(d);
		if (!e) {
			if (errno)
				fail(path, "readdir", strerror(errno), "readable");
			break;
		}
		if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
			continue;
		snprintf(kind, sizeof(kind), "%s/%s", strcmp(path, "/") ? path : "", e->d_name);
		if (!strcmp(kind, "/lost+found"))
			continue;
		snprintf(real, sizeof(real), "%s%s", root, kind);
		one(real, kind);
		if (e->d_type == DT_DIR)
			folder(root, kind);
	}
	closedir(d);
}

int main(int argc, char **argv)
{
	setvbuf(stdout, NULL, _IOLBF, 0);
	const char *root = argc > 2 ? argv[2] : "/mnt";
	if (argc < 2 || read_table(argv[1]))
		return 2;
	if (mount("/", root, NULL, MS_BIND, NULL)) {
		printf("FAIL bind mount of / on %s: %s\n", root, strerror(errno));
		return 2;
	}
	struct timespec a, b;
	clock_gettime(CLOCK_MONOTONIC, &a);
	one(root, "/");
	folder(root, "/");
	clock_gettime(CLOCK_MONOTONIC, &b);
	size_t there = 0;
	for (size_t i = 0; i < n_rows; i++) {
		if (rows[i].seen)
			there++;
		else
			fail(rows[i].path, "file", "missing", "on the disk");
	}
	if (umount2(root, 0))
		printf("umount %s: %s\n", root, strerror(errno));
	printf("%s %zu of %zu entries compared, %llu MiB read, %lu differences, %.1f s\n", errors ? "FAIL" : "OK", there, n_rows,
	       (unsigned long long)(bytes >> 20), errors, (double)(b.tv_sec - a.tv_sec) + (double)(b.tv_nsec - a.tv_nsec) / 1e9);
	return errors ? 1 : 0;
}
