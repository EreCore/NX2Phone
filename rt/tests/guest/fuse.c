// SPDX-License-Identifier: GPL-2.0-or-later
/* A file system of its own through /dev/fuse, as the phone's media provider has
 * one for the user's files: one thread answers, the other reads and writes the
 * file, through the kernel's cache and past it (FOPEN_DIRECT_IO). Without an
 * MMU the kernel once could not reach the buffers of either.
 * Project maintainer: EreCore (Dean Schroeder) */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fuse.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <unistd.h>

#define SIZE 700000u
static unsigned char content[SIZE], got[SIZE], want[SIZE];
static int dev, direct;
static _Atomic int requests, wrong, listed;
static uint32_t kind;	/* of the request that is being answered */

static void answer(uint64_t unique, int error, const void *body, size_t n)
{
	struct fuse_out_header h = { .len = (uint32_t)(sizeof(h) + n), .error = error, .unique = unique };
	struct iovec v[2] = { { &h, sizeof(h) }, { (void *)body, n } };
	/* the end of the mount does not wait for the answer to a RELEASE */
	if (writev(dev, v, n ? 2 : 1) != (ssize_t)h.len && !((kind == FUSE_RELEASE || kind == FUSE_RELEASEDIR) && errno == ENOENT)) {
		printf("answer %llu (%d, %zu bytes) to a request of kind %u: %s\n", (unsigned long long)unique, error, n, kind, strerror(errno));
		wrong++;
	}
}

static struct fuse_attr attributes(uint64_t node)
{
	return (struct fuse_attr){ .ino = node, .size = node == 2 ? SIZE : 0, .mode = node == 2 ? S_IFREG | 0666 : S_IFDIR | 0755, .nlink = 1, .blksize = 4096 };
}

/* the directory: "file" and then ENTRIES long names, a few pages of them */
#define ENTRIES 300
static void list(const struct fuse_in_header *h, const struct fuse_read_in *i, int plus)
{
	static uint64_t out[4096];
	size_t n = 0;
	for (uint64_t k = i->offset; k <= ENTRIES; k++) {
		char name[80];
		const int len = k ? snprintf(name, sizeof(name), "entry %03u of a directory that needs several pages", (unsigned)k) : snprintf(name, sizeof(name), "file");
		const size_t head = plus ? FUSE_NAME_OFFSET_DIRENTPLUS : FUSE_NAME_OFFSET, whole = FUSE_DIRENT_ALIGN(head + (size_t)len);
		if (n + whole > i->size || n + whole > sizeof(out))
			break;
		char *at = (char *)out + n;
		memset(at, 0, whole);
		struct fuse_dirent *d = plus ? &((struct fuse_direntplus *)at)->dirent : (struct fuse_dirent *)at;
		if (plus && !k)
			((struct fuse_direntplus *)at)->entry_out = (struct fuse_entry_out){ .nodeid = 2, .attr = attributes(2) };
		*d = (struct fuse_dirent){ .ino = 2 + k, .off = k + 1, .namelen = (uint32_t)len, .type = S_IFREG >> 12 };
		memcpy(d->name, name, (size_t)len);
		n += whole;
	}
	answer(h->unique, 0, out, n);
}

static void *serve(void *arg)
{
	static unsigned char buf[(1u << 20) + 4096];
	(void)arg;
	for (;;) {
		const ssize_t n = read(dev, buf, sizeof(buf));
		if (n < 0 && (errno == EINTR || errno == ENOENT))
			continue;
		if (n < 0) {
			if (errno != ENODEV) {   /* that is the end of the mount */
				printf("reading a request: %s\n", strerror(errno));
				wrong++;
			}
			return NULL;
		}
		const struct fuse_in_header *h = (void *)buf;
		const void *in = h + 1;
		requests++;
		kind = h->opcode;
		if (h->opcode == FUSE_INIT) {
			const struct fuse_init_in *i = in;
			struct fuse_init_out o = { .major = FUSE_KERNEL_VERSION, .minor = i->minor < FUSE_KERNEL_MINOR_VERSION ? i->minor : FUSE_KERNEL_MINOR_VERSION,
						   .max_readahead = i->max_readahead, .max_write = 1u << 17, .max_background = 8,
						   .flags = FUSE_BIG_WRITES | FUSE_MAX_PAGES | (direct ? FUSE_DO_READDIRPLUS : 0), .max_pages = 32 };
			answer(h->unique, 0, &o, sizeof(o));
		} else if (h->opcode == FUSE_LOOKUP) {
			struct fuse_entry_out o = { .nodeid = 2, .attr = attributes(2) };
			answer(h->unique, strcmp(in, "file") ? -ENOENT : 0, &o, strcmp(in, "file") ? 0 : sizeof(o));
		} else if (h->opcode == FUSE_GETATTR || h->opcode == FUSE_SETATTR) {
			struct fuse_attr_out o = { .attr = attributes(h->nodeid) };
			answer(h->unique, 0, &o, sizeof(o));
		} else if (h->opcode == FUSE_READDIR || h->opcode == FUSE_READDIRPLUS) {
			listed |= h->opcode == FUSE_READDIR ? 1 : 2;
			list(h, in, h->opcode == FUSE_READDIRPLUS);
		} else if (h->opcode == FUSE_OPEN || h->opcode == FUSE_OPENDIR) {
			struct fuse_open_out o = { .fh = 1, .open_flags = direct && h->opcode == FUSE_OPEN ? FOPEN_DIRECT_IO : 0 };
			answer(h->unique, 0, &o, sizeof(o));
		} else if (h->opcode == FUSE_READ) {
			const struct fuse_read_in *i = in;
			const size_t left = i->offset < SIZE ? SIZE - i->offset : 0;
			answer(h->unique, 0, content + i->offset, i->size < left ? i->size : left);
		} else if (h->opcode == FUSE_WRITE) {
			const struct fuse_write_in *i = in;
			struct fuse_write_out o = { .size = i->size };
			memcpy(content + i->offset, i + 1, i->size);
			answer(h->unique, 0, &o, sizeof(o));
		} else if (h->opcode != FUSE_FORGET && h->opcode != FUSE_BATCH_FORGET && h->opcode != FUSE_INTERRUPT) {
			answer(h->unique, h->opcode == FUSE_RELEASE || h->opcode == FUSE_RELEASEDIR || h->opcode == FUSE_FLUSH || h->opcode == FUSE_FSYNC ? 0 : -ENOSYS, NULL, 0);
		}
	}
}

static const char *volatile step = "start";
static void late(int s) { (void)s; write(1, "stands still at: ", 17); write(1, step, strlen(step)); write(1, "\n", 1); _exit(2); }

#define CHECK(c, what) do { step = what; if (!(c)) { printf("fuse: %s (%s), errno %d\n", what, direct ? "direct" : "cached", errno); return 1; } } while (0)

static int round_trip(const char *path)
{
	int f = open(path, O_RDWR);
	CHECK(f >= 0, "open");
	CHECK(pread(f, got, SIZE, 0) == SIZE && !memcmp(got, want, SIZE), "read all");
	CHECK(pread(f, got, 100000, 12345) == 100000 && !memcmp(got, want + 12345, 100000), "read a part at an odd place");
	CHECK(pread(f, got, 5000, SIZE - 1000) == 1000 && !memcmp(got, want + SIZE - 1000, 1000), "read over the end");
	for (unsigned i = 0; i < 300000; i++)
		got[i] = want[4321 + i] = (unsigned char)(i * 7 + direct + 3);
	CHECK(pwrite(f, got, 300000, 4321) == 300000 && !fsync(f), "write");
	CHECK(!memcmp(content, want, SIZE), "what was written has arrived");
	errno = 0;
	void *volatile nowhere = (void *)16;
	CHECK(pread(f, nowhere, 4096, 0) == -1 && errno == EFAULT, "a buffer that is none");
	CHECK(pread(f, got, SIZE, 0) == SIZE && !memcmp(got, want, SIZE), "read after that");
	return close(f);
}

static int listing(const char *path)
{
	int n = 0, first = 0;
	DIR *d = opendir(path);
	CHECK(d, "open the directory");
	for (struct dirent *e; (errno = 0, e = readdir(d)); n++)
		first |= !strcmp(e->d_name, "file");
	CHECK(!errno && first && n == ENTRIES + 1, "every name in the directory");
	return closedir(d);
}

int main(void)
{
	char opt[100];
	pthread_t t;
	setvbuf(stdout, NULL, _IONBF, 0);
	signal(SIGALRM, late);
	alarm(20);   /* an answer that is lost would keep the reader forever */
	mkdir("/tmp", 0777);
	mkdir("/tmp/fuse", 0777);
	for (unsigned i = 0; i < SIZE; i++)
		content[i] = want[i] = (unsigned char)(i * 31 + (i >> 9));
	for (direct = 0; direct < 2; direct++) {
		dev = open("/dev/fuse", O_RDWR | O_CLOEXEC);
		if (dev < 0 && errno == ENOENT && !mknod("/tmp/fusedev", S_IFCHR | 0600, 10 << 8 | 229))
			dev = open("/tmp/fusedev", O_RDWR | O_CLOEXEC);
		CHECK(dev >= 0, "/dev/fuse");
		snprintf(opt, sizeof(opt), "fd=%d,rootmode=40000,user_id=0,group_id=0,allow_other", dev);
		CHECK(!mount("fuse", "/tmp/fuse", "fuse", MS_NOSUID | MS_NODEV, opt), "mount");
		CHECK(!pthread_create(&t, NULL, serve, NULL), "thread");
		if (round_trip("/tmp/fuse/file") || listing("/tmp/fuse"))
			return 1;
		CHECK(!umount("/tmp/fuse"), "umount");
		step = "the end of the thread that answers";
		pthread_join(t, NULL);
		close(dev);
		CHECK(!wrong, "every request was read and answered");
	}
	CHECK(listed == 3, "both ways to list a directory");
	printf("fuse: %d requests, all right\n", requests);
	return 0;
}
