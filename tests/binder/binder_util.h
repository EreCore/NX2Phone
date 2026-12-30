/* SPDX-License-Identifier: GPL-2.0-or-later
 * Shared raw-ioctl binder helpers, checksums, and latency stats for guest tests.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#ifndef NX2P_BINDER_UTIL_H
#define NX2P_BINDER_UTIL_H

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/android/binder.h>
#include <linux/android/binderfs.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define B_VM_SIZE ((1U << 20) - (4096U * 2U)) /* 1 MiB - 8 KiB, standard size */
#define B_FS_DIR  "/dev/binderfs"
#define B_DEV     "/dev/binderfs/binder"
#define B_CTL     "/dev/binderfs/binder-control"

static int b_fails;
static int b_checks;

#define B_CHECK(cond, ...) do { \
	b_checks++; \
	if (!(cond)) { \
		b_fails++; \
		fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
		fprintf(stderr, __VA_ARGS__); \
		fprintf(stderr, " (errno=%d %s)\n", errno, strerror(errno)); \
		fflush(stderr); \
	} \
} while (0)

#define B_REPORT(name) do { \
	printf("SUMMARY %s: checks=%d failures=%d %s\n", \
	       (name), b_checks, b_fails, b_fails ? "FAIL" : "PASS"); \
	fflush(stdout); \
} while (0)

static inline uint64_t b_now_ns(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static inline uint64_t b_fnv1a(const void *data, size_t len)
{
	const uint8_t *p = (const uint8_t *)data;
	uint64_t h = 14695981039346656037ULL;

	for (size_t i = 0; i < len; i++) {
		h ^= p[i];
		h *= 1099511628211ULL;
	}
	return h;
}

static inline void b_fill_pattern(void *buf, size_t len, uint32_t seed)
{
	uint8_t *p = (uint8_t *)buf;
	uint32_t x = seed ^ 0x9e3779b9U;

	for (size_t i = 0; i < len; i++) {
		x ^= x << 13;
		x ^= x >> 17;
		x ^= x << 5;
		p[i] = (uint8_t)(x & 0xffU);
	}
}

struct b_lat {
	uint64_t *ns;
	size_t n;
	size_t cap;
};

static inline void b_lat_init(struct b_lat *l, size_t cap)
{
	l->ns = (uint64_t *)calloc(cap ? cap : 1, sizeof(uint64_t));
	l->n = 0;
	l->cap = l->ns ? cap : 0;
}

static inline void b_lat_add(struct b_lat *l, uint64_t dt_ns)
{
	if (l->n < l->cap)
		l->ns[l->n++] = dt_ns;
}

static int b_cmp_u64(const void *a, const void *b)
{
	uint64_t x = *(const uint64_t *)a;
	uint64_t y = *(const uint64_t *)b;

	return (x > y) - (x < y);
}

static inline void b_lat_print(const char *label, struct b_lat *l)
{
	if (!l->n) {
		printf("LATENCY %s: n=0\n", label);
		return;
	}
	qsort(l->ns, l->n, sizeof(uint64_t), b_cmp_u64);
	uint64_t med = l->ns[l->n / 2];
	uint64_t p99 = l->ns[(l->n * 99) / 100];
	uint64_t maxv = l->ns[l->n - 1];
	printf("LATENCY %s: n=%zu median=%.1f us p99=%.1f us max=%.1f us\n",
	       label, l->n, med / 1000.0, p99 / 1000.0, maxv / 1000.0);
	fflush(stdout);
}

static inline void b_lat_free(struct b_lat *l)
{
	free(l->ns);
	l->ns = NULL;
	l->n = l->cap = 0;
}

static inline int b_mount_binderfs(void)
{
	mkdir(B_FS_DIR, 0755);
	if (mount("binder", B_FS_DIR, "binder", 0, "stats=global") < 0 && errno != EBUSY)
		return -1;
	return 0;
}

struct b_ctx {
	int fd;
	void *vm;
	size_t vm_size;
};

static inline int b_open_flags(struct b_ctx *c, const char *dev, size_t vm_size, int open_flags, int map_flags)
{
	memset(c, 0, sizeof(*c));
	c->fd = open(dev, open_flags);
	if (c->fd < 0)
		return -1;
	struct binder_version ver = { 0 };
	if (ioctl(c->fd, BINDER_VERSION, &ver) < 0 || ver.protocol_version != BINDER_CURRENT_PROTOCOL_VERSION) {
		close(c->fd);
		c->fd = -1;
		return -1;
	}
	c->vm = mmap(NULL, vm_size, PROT_READ, map_flags, c->fd, 0);
	if (c->vm == MAP_FAILED) {
		c->vm = NULL;
		close(c->fd);
		c->fd = -1;
		return -1;
	}
	c->vm_size = vm_size;
	return 0;
}

static inline int b_open(struct b_ctx *c, const char *dev, size_t vm_size)
{
	return b_open_flags(c, dev, vm_size, O_RDWR | O_CLOEXEC, MAP_PRIVATE | MAP_NORESERVE);
}

static inline void b_close(struct b_ctx *c)
{
	if (c->vm) {
		munmap(c->vm, c->vm_size);
		c->vm = NULL;
	}
	if (c->fd >= 0) {
		close(c->fd);
		c->fd = -1;
	}
}

static inline int b_write_read(int fd, const void *wbuf, size_t wlen, void *rbuf, size_t rlen,
			       size_t *wcons, size_t *rcons)
{
	struct binder_write_read bwr;

	memset(&bwr, 0, sizeof(bwr));
	bwr.write_buffer = (binder_uintptr_t)(uintptr_t)wbuf;
	bwr.write_size = wlen;
	bwr.read_buffer = (binder_uintptr_t)(uintptr_t)rbuf;
	bwr.read_size = rlen;
	int r;
	do {
		r = ioctl(fd, BINDER_WRITE_READ, &bwr);
	} while (r < 0 && errno == EINTR);
	if (wcons)
		*wcons = (size_t)bwr.write_consumed;
	if (rcons)
		*rcons = (size_t)bwr.read_consumed;
	return r;
}

static inline int b_enter_looper(int fd)
{
	uint32_t cmd = BC_ENTER_LOOPER;
	return b_write_read(fd, &cmd, sizeof(cmd), NULL, 0, NULL, NULL);
}

static inline int b_register_looper(int fd)
{
	uint32_t cmd = BC_REGISTER_LOOPER;
	return b_write_read(fd, &cmd, sizeof(cmd), NULL, 0, NULL, NULL);
}

static inline int b_free_buffer(int fd, binder_uintptr_t ptr)
{
	struct __attribute__((packed)) {
		uint32_t cmd;
		binder_uintptr_t ptr;
	} msg = { BC_FREE_BUFFER, ptr };
	return b_write_read(fd, &msg, sizeof(msg), NULL, 0, NULL, NULL);
}

static inline int b_send_handle_cmd(int fd, uint32_t cmd, uint32_t handle)
{
	uint32_t buf[2] = { cmd, handle };
	return b_write_read(fd, buf, sizeof(buf), NULL, 0, NULL, NULL);
}

static inline int b_send_ptr_cookie(int fd, uint32_t cmd, binder_uintptr_t ptr, binder_uintptr_t cookie)
{
	struct __attribute__((packed)) {
		uint32_t cmd;
		binder_uintptr_t ptr;
		binder_uintptr_t cookie;
	} msg = { cmd, ptr, cookie };
	return b_write_read(fd, &msg, sizeof(msg), NULL, 0, NULL, NULL);
}

static inline int b_send_handle_cookie(int fd, uint32_t cmd, uint32_t handle, binder_uintptr_t cookie)
{
	struct __attribute__((packed)) {
		uint32_t cmd;
		struct binder_handle_cookie hc;
	} msg;
	msg.cmd = cmd;
	msg.hc.handle = handle;
	msg.hc.cookie = cookie;
	return b_write_read(fd, &msg, sizeof(msg), NULL, 0, NULL, NULL);
}

static inline int b_send_txn(int fd, uint32_t bc_cmd, const struct binder_transaction_data *tr)
{
	struct __attribute__((packed)) {
		uint32_t cmd;
		struct binder_transaction_data tr;
	} msg;
	msg.cmd = bc_cmd;
	msg.tr = *tr;
	return b_write_read(fd, &msg, sizeof(msg), NULL, 0, NULL, NULL);
}

static inline int b_send_txn_sg(int fd, uint32_t bc_cmd, const struct binder_transaction_data_sg *tr_sg)
{
	struct __attribute__((packed)) {
		uint32_t cmd;
		struct binder_transaction_data_sg tr;
	} msg;
	msg.cmd = bc_cmd;
	msg.tr = *tr_sg;
	return b_write_read(fd, &msg, sizeof(msg), NULL, 0, NULL, NULL);
}

/* Spawn a child process running the same binary with role arguments. */
static inline pid_t b_spawn(const char *self, const char *arg1, const char *arg2, const char *arg3)
{
	pid_t pid = fork();
	if (pid == 0) {
		char *argv[6];
		int n = 0;
		argv[n++] = (char *)self;
		if (arg1)
			argv[n++] = (char *)arg1;
		if (arg2)
			argv[n++] = (char *)arg2;
		if (arg3)
			argv[n++] = (char *)arg3;
		argv[n] = NULL;
		execv(self, argv);
		_exit(127);
	}
	return pid;
}

static inline int b_wait_ok(pid_t pid)
{
	int st = 0;
	while (waitpid(pid, &st, 0) < 0) {
		if (errno != EINTR)
			return -1;
	}
	return (WIFEXITED(st) && WEXITSTATUS(st) == 0) ? 0 : -1;
}

/* Wait for a named service readiness sentinel file in /tmp. */
static inline int b_wait_file(const char *path, int timeout_ms)
{
	for (int i = 0; i < timeout_ms; i++) {
		if (access(path, F_OK) == 0)
			return 0;
		usleep(1000);
	}
	return -1;
}

static inline void b_touch_file(const char *path)
{
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd >= 0)
		close(fd);
}

#endif /* NX2P_BINDER_UTIL_H */
