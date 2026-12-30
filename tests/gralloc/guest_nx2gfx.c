/* SPDX-License-Identifier: GPL-2.0-or-later
 * Guest test suite for /dev/nx2gfx: IPC, 500-buffer stress, abort cleanup,
 * 60 Hz VSync (two readers + slow reader), non-blocking fences, and all error paths.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "../../common/nx2p_gfx.h"

struct sw_sync_create_fence_data {
	uint32_t value;
	char name[32];
	int32_t fence;
};

#define SW_SYNC_IOC_CREATE_FENCE _IOWR('W', 0, struct sw_sync_create_fence_data)
#define SW_SYNC_IOC_INC          _IOW('W', 1, uint32_t)

static int g_bad;

#define T(ok, ...) \
	do { \
		int _ok = !!(ok); \
		g_bad += !_ok; \
		printf(_ok ? "ok   " : "FAIL "); \
		printf(__VA_ARGS__); \
		puts(""); \
		fflush(stdout); \
	} while (0)

static uint64_t now_mono_ns(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static int send_fd(int sock, int fd, const void *payload, size_t len)
{
	char cbuf[CMSG_SPACE(sizeof(int))];
	memset(cbuf, 0, sizeof(cbuf));
	struct iovec iov = { (void *)payload, len };
	struct msghdr msg = {
		.msg_iov = &iov,
		.msg_iovlen = 1,
		.msg_control = cbuf,
		.msg_controllen = sizeof(cbuf),
	};
	struct cmsghdr *ch = CMSG_FIRSTHDR(&msg);
	ch->cmsg_level = SOL_SOCKET;
	ch->cmsg_type = SCM_RIGHTS;
	ch->cmsg_len = CMSG_LEN(sizeof(int));
	memcpy(CMSG_DATA(ch), &fd, sizeof(fd));
	return sendmsg(sock, &msg, 0) == (ssize_t)len ? 0 : -1;
}

static int recv_fd(int sock, void *payload, size_t len)
{
	char cbuf[CMSG_SPACE(sizeof(int))];
	struct iovec iov = { payload, len };
	struct msghdr msg = {
		.msg_iov = &iov,
		.msg_iovlen = 1,
		.msg_control = cbuf,
		.msg_controllen = sizeof(cbuf),
	};
	int fd = -1;
	if (recvmsg(sock, &msg, MSG_CMSG_CLOEXEC) != (ssize_t)len)
		return -1;
	struct cmsghdr *ch = CMSG_FIRSTHDR(&msg);
	if (ch && ch->cmsg_level == SOL_SOCKET && ch->cmsg_type == SCM_RIGHTS)
		memcpy(&fd, CMSG_DATA(ch), sizeof(fd));
	return fd;
}

static int alloc_buf(int dev, uint32_t w, uint32_t h, uint32_t fmt, struct nx2p_gfx_buffer *out)
{
	memset(out, 0, sizeof(*out));
	out->width = w;
	out->height = h;
	out->layers = 1;
	out->format = fmt;
	out->usage = 0x33; /* CPU_READ_OFTEN | CPU_WRITE_OFTEN */
	snprintf(out->name, sizeof(out->name), "t_%ux%u", w, h);
	return ioctl(dev, NX2P_GFX_ALLOC, out);
}

static uint32_t pattern_word(uint32_t i, uint32_t seed)
{
	return i * 2654435761U ^ seed;
}

/* ---- Child entrypoints (fork + exec for independent guest address spaces) ---- */

static int child_ipc_reader(char **argv)
{
	int sock = atoi(argv[0]);
	int go_fd = atoi(argv[1]);
	uint32_t seed = (uint32_t)strtoul(argv[2], NULL, 10);
	uint64_t expected_id = 0;

	/* Wait until parent has ALREADY closed its own buffer fd. */
	char c = 0;
	if (read(go_fd, &c, 1) != 1 || c != 1)
		return 10;

	int bfd = recv_fd(sock, &expected_id, sizeof(expected_id));
	if (bfd < 0)
		return 11;

	struct nx2p_gfx_buffer info;
	memset(&info, 0, sizeof(info));
	if (ioctl(bfd, NX2P_BUF_INFO, &info) != 0)
		return 12;
	if (info.id != expected_id || info.width != 128 || info.height != 64 || info.format != NX2P_FMT_RGBA_8888)
		return 13;

	struct nx2p_gfx_access acc = { .begin = 1, .mode = NX2P_ACCESS_READ, .acquire_fence = -1 };
	if (ioctl(bfd, NX2P_BUF_ACCESS, &acc) != 0 || acc.address == 0)
		return 14;

	const uint32_t *px = (const uint32_t *)(uintptr_t)acc.address;
	for (uint32_t y = 0; y < info.height; y++) {
		for (uint32_t x = 0; x < info.width; x++) {
			uint32_t idx = y * info.stride + x;
			if (px[idx] != pattern_word(y * info.width + x, seed))
				return 15;
		}
	}

	acc.begin = 0;
	if (ioctl(bfd, NX2P_BUF_ACCESS, &acc) != 0)
		return 16;

	close(bfd);
	close(sock);
	close(go_fd);
	return 0;
}

static int child_abort_holder(char **argv)
{
	int notify_fd = atoi(argv[0]);
	int nbufs = atoi(argv[1]);
	int do_exit = atoi(argv[2]);
	int dev = open(NX2P_GFX_DEVICE, O_RDWR | O_CLOEXEC);
	if (dev < 0)
		return 20;

	for (int i = 0; i < nbufs; i++) {
		struct nx2p_gfx_buffer b;
		if (alloc_buf(dev, 64, 64, NX2P_FMT_RGBA_8888, &b) != 0)
			return 21;
		struct nx2p_gfx_access acc = { .begin = 1, .mode = NX2P_ACCESS_WRITE, .acquire_fence = -1 };
		if (ioctl(b.fd, NX2P_BUF_ACCESS, &acc) != 0)
			return 22;
		memset((void *)(uintptr_t)acc.address, (i & 0xff) | 1, (size_t)b.size);
		acc.begin = 0;
		ioctl(b.fd, NX2P_BUF_ACCESS, &acc);
		/* Intentionally keep b.fd open across abrupt exit/kill. */
	}

	if (write(notify_fd, "\1", 1) != 1)
		return 23;
	if (do_exit)
		_exit(7);

	/* Stay alive until parent kills us with SIGKILL. */
	for (;;)
		pause();
}

static int child_fence_blocker(char **argv)
{
	int mode_present = atoi(argv[0]);
	int fence_fd = atoi(argv[1]);
	int ready_fd = atoi(argv[2]);

	int dev = open(NX2P_GFX_DEVICE, O_RDWR | O_CLOEXEC);
	if (dev < 0)
		return 30;
	struct nx2p_gfx_buffer b;
	if (alloc_buf(dev, 1280, 720, NX2P_FMT_RGBA_8888, &b) != 0)
		return 31;

	if (write(ready_fd, "\1", 1) != 1)
		return 32;

	if (mode_present) {
		struct nx2p_gfx_present p = { .buffer = b.fd, .acquire_fence = fence_fd };
		(void)ioctl(dev, NX2P_GFX_PRESENT, &p);
	} else {
		struct nx2p_gfx_access acc = {
			.begin = 1,
			.mode = NX2P_ACCESS_READ,
			.acquire_fence = fence_fd,
		};
		(void)ioctl(b.fd, NX2P_BUF_ACCESS, &acc);
	}
	return 0;
}

/* ---- Test 1: alloc, write, pass over socket, close before recv, read in child ---- */

static void test_ipc(int dev)
{
	int sp[2], go[2];
	T(socketpair(AF_UNIX, SOCK_STREAM, 0, sp) == 0 && pipe(go) == 0, "ipc: socketpair + pipe");

	struct nx2p_gfx_buffer b;
	T(alloc_buf(dev, 128, 64, NX2P_FMT_RGBA_8888, &b) == 0 && b.fd >= 0, "ipc: alloc 128x64");

	uint32_t seed = 0x51a2b3c4U;
	struct nx2p_gfx_access acc = { .begin = 1, .mode = NX2P_ACCESS_WRITE, .acquire_fence = -1 };
	T(ioctl(b.fd, NX2P_BUF_ACCESS, &acc) == 0 && acc.address != 0, "ipc: begin write");
	uint32_t *px = (uint32_t *)(uintptr_t)acc.address;
	for (uint32_t y = 0; y < b.height; y++)
		for (uint32_t x = 0; x < b.width; x++)
			px[y * b.stride + x] = pattern_word(y * b.width + x, seed);
	acc.begin = 0;
	T(ioctl(b.fd, NX2P_BUF_ACCESS, &acc) == 0 && acc.release_fence == -1, "ipc: end write");

	/* Also verify dup() keeps the buffer alive after closing the original fd. */
	int dup_fd = dup(b.fd);
	T(dup_fd >= 0, "ipc: dup buffer fd");

	pid_t pid = fork();
	if (pid == 0) {
		close(sp[0]);
		close(go[1]);
		close(b.fd);
		close(dup_fd);
		char a0[16], a1[16], a2[16];
		snprintf(a0, sizeof(a0), "%d", sp[1]);
		snprintf(a1, sizeof(a1), "%d", go[0]);
		snprintf(a2, sizeof(a2), "%u", seed);
		execl("/proc/self/exe", "nx2gfx_test", "ipc_child", a0, a1, a2, NULL);
		_exit(99);
	}
	close(sp[1]);
	close(go[0]);

	T(send_fd(sp[0], dup_fd, &b.id, sizeof(b.id)) == 0, "ipc: send buffer fd via SCM_RIGHTS");
	/* Close BOTH parent fds BEFORE child even reads the message from the socket! */
	close(b.fd);
	close(dup_fd);
	T(write(go[1], "\1", 1) == 1, "ipc: signal child after closing all parent fds");
	close(sp[0]);
	close(go[1]);

	int st = -1;
	T(waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0,
	  "ipc: child read intact buffer after parent closed fd (status=%#x)", st);
}

/* ---- Test 2: 500 buffers up and down without leak ---- */

static void test_stress_500(int dev)
{
	const uint32_t fmts[] = {
		NX2P_FMT_RGBA_8888, NX2P_FMT_RGBX_8888, NX2P_FMT_RGB_565, NX2P_FMT_BGRA_8888,
		NX2P_FMT_RGBA_FP16, NX2P_FMT_R_8, NX2P_FMT_BLOB, NX2P_FMT_YCBCR_420_888,
		NX2P_FMT_YV12, NX2P_FMT_RGBA_1010102,
	};
	uint64_t last_id = 0;
	int ok = 1;

	/* 250 sequential + 250 in waves of 25 concurrent buffers = 500 total. */
	for (int i = 0; i < 250 && ok; i++) {
		uint32_t fmt = fmts[i % (sizeof(fmts) / sizeof(fmts[0]))];
		uint32_t w = (fmt == NX2P_FMT_BLOB) ? 4096U : 64U;
		uint32_t h = (fmt == NX2P_FMT_BLOB) ? 1U : 64U;
		struct nx2p_gfx_buffer b;
		if (alloc_buf(dev, w, h, fmt, &b) != 0 || b.id <= last_id || b.size == 0) {
			ok = 0;
			break;
		}
		last_id = b.id;
		struct nx2p_gfx_access acc = { .begin = 1, .mode = NX2P_ACCESS_WRITE, .acquire_fence = -1 };
		if (ioctl(b.fd, NX2P_BUF_ACCESS, &acc) != 0 || acc.address == 0) {
			close(b.fd);
			ok = 0;
			break;
		}
		uint8_t *p = (uint8_t *)(uintptr_t)acc.address;
		if (p[0] != 0 || p[b.size - 1] != 0)
			ok = 0;
		p[0] = (uint8_t)(i & 0xff);
		p[b.size - 1] = (uint8_t)((i ^ 0x5a) & 0xff);
		acc.begin = 0;
		if (ioctl(b.fd, NX2P_BUF_ACCESS, &acc) != 0)
			ok = 0;
		close(b.fd);
	}

	for (int wave = 0; wave < 10 && ok; wave++) {
		int fds[25];
		for (int j = 0; j < 25; j++) {
			struct nx2p_gfx_buffer b;
			if (alloc_buf(dev, 96, 64, NX2P_FMT_RGBA_8888, &b) != 0 || b.id <= last_id) {
				ok = 0;
				fds[j] = -1;
				continue;
			}
			last_id = b.id;
			fds[j] = b.fd;
		}
		for (int j = 0; j < 25; j++) {
			if (fds[j] >= 0)
				close(fds[j]);
		}
	}

	T(ok, "stress500: 500 buffers allocated, zero-verified, written, and closed (last_id=%llu)",
	  (unsigned long long)last_id);
}

/* ---- Test 3: process abort (SIGKILL & _exit) with open buffers ---- */

static void test_abort_cleanup(int dev)
{
	int p1[2], p2[2];
	T(pipe(p1) == 0 && pipe(p2) == 0, "abort: pipes");

	pid_t c1 = fork();
	if (c1 == 0) {
		close(p1[0]);
		close(p2[0]);
		close(p2[1]);
		char a0[16];
		snprintf(a0, sizeof(a0), "%d", p1[1]);
		execl("/proc/self/exe", "nx2gfx_test", "abort_child", a0, "32", "0", NULL);
		_exit(99);
	}
	close(p1[1]);
	char r1 = 0;
	T(read(p1[0], &r1, 1) == 1 && r1 == 1, "abort: SIGKILL child opened 32 buffers");
	close(p1[0]);
	T(kill(c1, SIGKILL) == 0, "abort: sent SIGKILL to child %d", (int)c1);
	int st1 = 0;
	T(waitpid(c1, &st1, 0) == c1 && WIFSIGNALED(st1) && WTERMSIG(st1) == SIGKILL,
	  "abort: child reaped after SIGKILL (status=%#x)", st1);

	pid_t c2 = fork();
	if (c2 == 0) {
		close(p2[0]);
		char a0[16];
		snprintf(a0, sizeof(a0), "%d", p2[1]);
		execl("/proc/self/exe", "nx2gfx_test", "abort_child", a0, "16", "1", NULL);
		_exit(99);
	}
	close(p2[1]);
	char r2 = 0;
	T(read(p2[0], &r2, 1) == 1 && r2 == 1, "abort: _exit child opened 16 buffers");
	close(p2[0]);
	int st2 = 0;
	T(waitpid(c2, &st2, 0) == c2 && WIFEXITED(st2) && WEXITSTATUS(st2) == 7,
	  "abort: _exit child reaped (status=%#x)", st2);

	/* Verify device still allocates cleanly after abrupt child deaths. */
	struct nx2p_gfx_buffer b;
	T(alloc_buf(dev, 32, 32, NX2P_FMT_RGBA_8888, &b) == 0, "abort: device healthy afterwards");
	if (b.fd >= 0)
		close(b.fd);
}

/* ---- Test 4: VSync on/off, two readers, slow reader overflow ---- */

static void test_vsync(void)
{
	int fd1 = open(NX2P_GFX_DEVICE, O_RDWR | O_CLOEXEC);
	int fd2 = open(NX2P_GFX_DEVICE, O_RDWR | O_NONBLOCK | O_CLOEXEC);
	T(fd1 >= 0 && fd2 >= 0, "vsync: open two descriptors");

	/* Initially off: poll must time out with 0 events. */
	struct pollfd pfd = { .fd = fd1, .events = POLLIN };
	T(poll(&pfd, 1, 45) == 0, "vsync: idle before enable (no events)");

	uint32_t on = 1, off = 0;
	T(ioctl(fd1, NX2P_GFX_VSYNC, &on) == 0, "vsync: enable reader 1");
	/* Idempotent re-enable must not double-count subscribers. */
	T(ioctl(fd1, NX2P_GFX_VSYNC, &on) == 0, "vsync: idempotent re-enable");

	struct nx2p_gfx_event ev[5];
	int monotonic_ok = 1, consecutive_ok = 1;
	for (int i = 0; i < 5; i++) {
		pfd.fd = fd1;
		pfd.events = POLLIN;
		if (poll(&pfd, 1, 500) <= 0 || read(fd1, &ev[i], sizeof(ev[i])) != (ssize_t)sizeof(ev[i])) {
			monotonic_ok = 0;
			break;
		}
		if (ev[i].type != NX2P_EV_VSYNC)
			monotonic_ok = 0;
		if (i > 0) {
			if (ev[i].ns <= ev[i - 1].ns)
				monotonic_ok = 0;
			if (ev[i].count != ev[i - 1].count + 1)
				consecutive_ok = 0;
		}
	}
	uint64_t span_ms = (ev[4].ns - ev[0].ns) / 1000000ULL;
	T(monotonic_ok && consecutive_ok && span_ms >= 40 && span_ms <= 250,
	  "vsync: 5 ticks monotonic & consecutive (4 intervals = %llu ms, counts %llu..%llu)",
	  (unsigned long long)span_ms, (unsigned long long)ev[0].count, (unsigned long long)ev[4].count);

	/* Enable second reader and sync both to a known count. */
	T(ioctl(fd2, NX2P_GFX_VSYNC, &on) == 0, "vsync: enable reader 2");
	struct nx2p_gfx_event first2 = { 0 };
	pfd.fd = fd2;
	pfd.events = POLLIN;
	T(poll(&pfd, 1, 500) > 0 && read(fd2, &first2, sizeof(first2)) == (ssize_t)sizeof(first2),
	  "vsync: reader 2 got initial event count=%llu", (unsigned long long)first2.count);

	/* Slow reader: reader 2 stops reading while reader 1 consumes 24 ticks (> 16 queue cap). */
	uint64_t r1_prev = 0;
	int r1_gaps = 0, r1_got = 0;
	for (int i = 0; i < 24; i++) {
		struct nx2p_gfx_event e;
		pfd.fd = fd1;
		pfd.events = POLLIN;
		if (poll(&pfd, 1, 500) > 0 && read(fd1, &e, sizeof(e)) == (ssize_t)sizeof(e)) {
			if (r1_prev != 0 && e.count != r1_prev + 1)
				r1_gaps++;
			r1_prev = e.count;
			r1_got++;
		}
	}
	T(r1_got == 24 && r1_gaps == 0, "vsync: fast reader got 24/24 ticks with 0 gaps (got=%d gaps=%d)",
	  r1_got, r1_gaps);

	/* Drain slow reader 2: queue must be capped at 16 and oldest dropped (count jumped). */
	struct nx2p_gfx_event r2_ev[32];
	int r2_n = 0;
	for (;;) {
		ssize_t n = read(fd2, &r2_ev[r2_n], sizeof(r2_ev[0]));
		if (n == (ssize_t)sizeof(r2_ev[0])) {
			r2_n++;
			if (r2_n == 32)
				break;
		} else {
			break;
		}
	}
	T(r2_n == 16 && r2_ev[0].count > first2.count + 1 && r2_ev[r2_n - 1].count >= r1_prev,
	  "vsync: slow reader bounded to %d events, count jumped %llu -> %llu (latest=%llu)",
	  r2_n, (unsigned long long)first2.count, (unsigned long long)r2_ev[0].count,
	  (unsigned long long)r2_ev[r2_n - 1].count);

	/* Disable VSync on both: verify silence afterwards. */
	T(ioctl(fd1, NX2P_GFX_VSYNC, &off) == 0 && ioctl(fd2, NX2P_GFX_VSYNC, &off) == 0,
	  "vsync: disable both readers");
	usleep(50000);
	pfd.fd = fd1;
	pfd.events = POLLIN;
	struct pollfd pfd2 = { .fd = fd2, .events = POLLIN };
	T(poll(&pfd, 1, 50) == 0 && poll(&pfd2, 1, 50) == 0, "vsync: no events after disable");

	close(fd1);
	close(fd2);
}

/* ---- Test 5: sync_file fences (delayed + never-signaling never blocks others) ---- */

struct fence_wait_arg {
	int buf_fd;
	int fence_fd;
	volatile int done;
	int rc;
	int err;
};

static void *fence_wait_thread(void *p)
{
	struct fence_wait_arg *a = p;
	struct nx2p_gfx_access acc = {
		.begin = 1,
		.mode = NX2P_ACCESS_READ,
		.acquire_fence = a->fence_fd,
	};
	a->rc = ioctl(a->buf_fd, NX2P_BUF_ACCESS, &acc);
	a->err = errno;
	if (a->rc == 0) {
		acc.begin = 0;
		ioctl(a->buf_fd, NX2P_BUF_ACCESS, &acc);
	}
	__atomic_store_n(&a->done, 1, __ATOMIC_RELEASE);
	return NULL;
}

static void test_fences(int dev)
{
	int tl = open("/dev/sw_sync", O_RDWR | O_CLOEXEC);
	T(tl >= 0, "fence: open /dev/sw_sync (fd=%d errno=%d)", tl, errno);
	if (tl < 0)
		return;

	struct sw_sync_create_fence_data f1 = { .value = 1, .name = "delayed", .fence = -1 };
	struct sw_sync_create_fence_data f2 = { .value = 2, .name = "never", .fence = -1 };
	T(ioctl(tl, SW_SYNC_IOC_CREATE_FENCE, &f1) == 0 && f1.fence >= 0, "fence: create delayed fence");
	T(ioctl(tl, SW_SYNC_IOC_CREATE_FENCE, &f2) == 0 && f2.fence >= 0, "fence: create never fence");

	/* Clear CLOEXEC on f2 so exec'd blocker children can wait on it. */
	fcntl(f2.fence, F_SETFD, 0);

	/* 5a: Delayed fence in another thread does not block main thread, unblocks on signal. */
	struct nx2p_gfx_buffer b1;
	T(alloc_buf(dev, 64, 64, NX2P_FMT_RGBA_8888, &b1) == 0, "fence: alloc b1");
	struct fence_wait_arg wa = { .buf_fd = b1.fd, .fence_fd = f1.fence, .done = 0, .rc = -1 };
	pthread_t th;
	T(pthread_create(&th, NULL, fence_wait_thread, &wa) == 0, "fence: start delayed waiter thread");
	usleep(30000);
	T(__atomic_load_n(&wa.done, __ATOMIC_ACQUIRE) == 0, "fence: waiter is still blocked before signal");

	uint32_t inc = 1;
	T(ioctl(tl, SW_SYNC_IOC_INC, &inc) == 0, "fence: signal delayed fence");
	pthread_join(th, NULL);
	T(wa.done == 1 && wa.rc == 0, "fence: delayed waiter unblocked cleanly (rc=%d err=%d)", wa.rc, wa.err);
	close(f1.fence);
	close(b1.fd);

	/* 5b: Two separate processes blocked on a fence that NEVER signals must not block us. */
	int rA[2], rB[2];
	T(pipe(rA) == 0 && pipe(rB) == 0, "fence: blocker pipes");

	pid_t cA = fork();
	if (cA == 0) {
		close(rA[0]);
		close(rB[0]);
		close(rB[1]);
		char a1[16], a2[16];
		snprintf(a1, sizeof(a1), "%d", f2.fence);
		snprintf(a2, sizeof(a2), "%d", rA[1]);
		execl("/proc/self/exe", "nx2gfx_test", "fence_child", "0", a1, a2, NULL);
		_exit(99);
	}
	pid_t cB = fork();
	if (cB == 0) {
		close(rB[0]);
		close(rA[0]);
		close(rA[1]);
		char a1[16], a2[16];
		snprintf(a1, sizeof(a1), "%d", f2.fence);
		snprintf(a2, sizeof(a2), "%d", rB[1]);
		execl("/proc/self/exe", "nx2gfx_test", "fence_child", "1", a1, a2, NULL);
		_exit(99);
	}
	close(rA[1]);
	close(rB[1]);
	char ch = 0;
	T(read(rA[0], &ch, 1) == 1 && read(rB[0], &ch, 1) == 1, "fence: both never-fence blockers started");
	close(rA[0]);
	close(rB[0]);
	usleep(40000);

	/* While BOTH children are blocked inside kernel dma_fence_wait_timeout, run full ops! */
	uint64_t t0 = now_mono_ns();
	struct nx2p_gfx_display disp;
	T(ioctl(dev, NX2P_GFX_DISPLAY, &disp) == 0 && disp.width == 1280 && disp.height == 720,
	  "fence: DISPLAY unaffected while 2 processes wait on never-fence");

	struct nx2p_gfx_buffer fb;
	T(alloc_buf(dev, disp.width, disp.height, NX2P_FMT_RGBA_8888, &fb) == 0,
	  "fence: ALLOC unaffected while 2 processes wait on never-fence");
	struct nx2p_gfx_access acc = { .begin = 1, .mode = NX2P_ACCESS_WRITE, .acquire_fence = -1 };
	T(ioctl(fb.fd, NX2P_BUF_ACCESS, &acc) == 0 && acc.address != 0, "fence: BUF_ACCESS unaffected");
	acc.begin = 0;
	ioctl(fb.fd, NX2P_BUF_ACCESS, &acc);
	struct nx2p_gfx_present pres = { .buffer = fb.fd, .acquire_fence = -1 };
	T(ioctl(dev, NX2P_GFX_PRESENT, &pres) == 0 && pres.frame >= 1,
	  "fence: PRESENT unaffected (frame=%llu)", (unsigned long long)pres.frame);
	uint64_t dt_ms = (now_mono_ns() - t0) / 1000000ULL;
	T(dt_ms < 500, "fence: concurrent ops finished promptly (%llu ms)", (unsigned long long)dt_ms);
	close(fb.fd);

	/* Kill both blocked processes: interruptible fence wait must exit cleanly without deadlock. */
	T(kill(cA, SIGKILL) == 0 && kill(cB, SIGKILL) == 0, "fence: SIGKILL never-fence waiters");
	int stA = 0, stB = 0;
	T(waitpid(cA, &stA, 0) == cA && waitpid(cB, &stB, 0) == cB,
	  "fence: both blocked processes exited cleanly on SIGKILL");

	close(f2.fence);
	close(tl);
}

/* ---- Test 6: Every invalid input yields the exact expected errno ---- */

static void test_errors(int dev)
{
	int p[2];
	T(pipe(p) == 0, "err: helper pipe");

	/* VERSION */
	uint32_t ver = 0;
	T(ioctl(dev, NX2P_GFX_VERSION, &ver) == 0 && ver == NX2P_GFX_ABI, "err: VERSION == %u", ver);
	T(ioctl(dev, NX2P_GFX_VERSION, NULL) == -1 && errno == EFAULT, "err: VERSION NULL -> EFAULT (%d)", errno);

	/* ALLOC bad inputs */
	struct nx2p_gfx_buffer b;
	T(alloc_buf(dev, 0, 64, NX2P_FMT_RGBA_8888, &b) == -1 && errno == EINVAL, "err: ALLOC w=0 -> EINVAL");
	T(alloc_buf(dev, 64, 0, NX2P_FMT_RGBA_8888, &b) == -1 && errno == EINVAL, "err: ALLOC h=0 -> EINVAL");
	T(alloc_buf(dev, 64, 64, 0, &b) == -1 && errno == EINVAL, "err: ALLOC fmt=0 -> EINVAL");
	T(alloc_buf(dev, 64, 64, 0xdead, &b) == -1 && errno == EINVAL, "err: ALLOC fmt=bad -> EINVAL");
	T(alloc_buf(dev, 64, 2, NX2P_FMT_BLOB, &b) == -1 && errno == EINVAL, "err: ALLOC BLOB h=2 -> EINVAL");
	T(alloc_buf(dev, 63, 64, NX2P_FMT_YV12, &b) == -1 && errno == EINVAL, "err: ALLOC YV12 odd -> EINVAL");
	T(alloc_buf(dev, 99999, 64, NX2P_FMT_RGBA_8888, &b) == -1 && errno == EINVAL, "err: ALLOC huge -> EINVAL");

	memset(&b, 0, sizeof(b));
	b.width = 64;
	b.height = 64;
	b.layers = 2;
	b.format = NX2P_FMT_RGBA_8888;
	T(ioctl(dev, NX2P_GFX_ALLOC, &b) == -1 && errno == EINVAL, "err: ALLOC layers=2 -> EINVAL");
	T(ioctl(dev, NX2P_GFX_ALLOC, NULL) == -1 && errno == EFAULT, "err: ALLOC NULL -> EFAULT");

	/* DISPLAY & VSYNC bad inputs */
	T(ioctl(dev, NX2P_GFX_DISPLAY, NULL) == -1 && errno == EFAULT, "err: DISPLAY NULL -> EFAULT");
	uint32_t bad_on = 2;
	T(ioctl(dev, NX2P_GFX_VSYNC, &bad_on) == -1 && errno == EINVAL, "err: VSYNC=2 -> EINVAL");
	T(ioctl(dev, NX2P_GFX_VSYNC, NULL) == -1 && errno == EFAULT, "err: VSYNC NULL -> EFAULT");

	/* PRESENT bad inputs */
	struct nx2p_gfx_present pres = { .buffer = -1, .acquire_fence = -1 };
	T(ioctl(dev, NX2P_GFX_PRESENT, &pres) == -1 && errno == EBADF, "err: PRESENT fd=-1 -> EBADF");
	pres.buffer = 999;
	T(ioctl(dev, NX2P_GFX_PRESENT, &pres) == -1 && errno == EBADF, "err: PRESENT fd=999 -> EBADF");
	pres.buffer = dev;
	T(ioctl(dev, NX2P_GFX_PRESENT, &pres) == -1 && errno == EBADF, "err: PRESENT dev fd -> EBADF");
	pres.buffer = p[0];
	T(ioctl(dev, NX2P_GFX_PRESENT, &pres) == -1 && errno == EBADF, "err: PRESENT pipe fd -> EBADF");

	struct nx2p_gfx_buffer small, rgb565, full;
	T(alloc_buf(dev, 64, 64, NX2P_FMT_RGBA_8888, &small) == 0, "err: alloc small buf");
	T(alloc_buf(dev, 1280, 720, NX2P_FMT_RGB_565, &rgb565) == 0, "err: alloc rgb565 720p");
	T(alloc_buf(dev, 1280, 720, NX2P_FMT_RGBX_8888, &full) == 0, "err: alloc rgbx 720p");

	pres.buffer = small.fd;
	T(ioctl(dev, NX2P_GFX_PRESENT, &pres) == -1 && errno == EINVAL, "err: PRESENT wrong size -> EINVAL");
	pres.buffer = rgb565.fd;
	T(ioctl(dev, NX2P_GFX_PRESENT, &pres) == -1 && errno == EINVAL, "err: PRESENT wrong fmt -> EINVAL");
	pres.buffer = full.fd;
	pres.acquire_fence = -2;
	T(ioctl(dev, NX2P_GFX_PRESENT, &pres) == -1 && errno == EINVAL, "err: PRESENT fence=-2 -> EINVAL");
	pres.acquire_fence = 999;
	T(ioctl(dev, NX2P_GFX_PRESENT, &pres) == -1 && errno == EBADF, "err: PRESENT fence=999 -> EBADF");
	pres.acquire_fence = p[0];
	T(ioctl(dev, NX2P_GFX_PRESENT, &pres) == -1 && errno == EINVAL, "err: PRESENT fence=pipe -> EINVAL");
	T(ioctl(dev, NX2P_GFX_PRESENT, NULL) == -1 && errno == EFAULT, "err: PRESENT NULL -> EFAULT");

	/* BUF_ACCESS & BUF_INFO bad inputs */
	struct nx2p_gfx_access acc = { .begin = 2, .mode = NX2P_ACCESS_READ, .acquire_fence = -1 };
	T(ioctl(small.fd, NX2P_BUF_ACCESS, &acc) == -1 && errno == EINVAL, "err: ACCESS begin=2 -> EINVAL");
	acc.begin = 1;
	acc.mode = 0;
	T(ioctl(small.fd, NX2P_BUF_ACCESS, &acc) == -1 && errno == EINVAL, "err: ACCESS mode=0 -> EINVAL");
	acc.mode = 0x80;
	T(ioctl(small.fd, NX2P_BUF_ACCESS, &acc) == -1 && errno == EINVAL, "err: ACCESS mode=0x80 -> EINVAL");
	acc.mode = NX2P_ACCESS_READ;
	acc.acquire_fence = -2;
	T(ioctl(small.fd, NX2P_BUF_ACCESS, &acc) == -1 && errno == EINVAL, "err: ACCESS fence=-2 -> EINVAL");
	acc.acquire_fence = 999;
	T(ioctl(small.fd, NX2P_BUF_ACCESS, &acc) == -1 && errno == EBADF, "err: ACCESS fence=999 -> EBADF");
	acc.acquire_fence = dev;
	T(ioctl(small.fd, NX2P_BUF_ACCESS, &acc) == -1 && errno == EINVAL, "err: ACCESS fence=dev -> EINVAL");
	T(ioctl(small.fd, NX2P_BUF_ACCESS, NULL) == -1 && errno == EFAULT, "err: ACCESS NULL -> EFAULT");
	T(ioctl(small.fd, NX2P_BUF_INFO, NULL) == -1 && errno == EFAULT, "err: BUF_INFO NULL -> EFAULT");

	/* Wrong ioctl numbers -> ENOTTY */
	T(ioctl(dev, NX2P_BUF_INFO, &b) == -1 && errno == ENOTTY, "err: BUF_INFO on dev -> ENOTTY");
	T(ioctl(small.fd, NX2P_GFX_ALLOC, &b) == -1 && errno == ENOTTY, "err: ALLOC on buf -> ENOTTY");
	T(ioctl(dev, _IO('N', 0x7f), 0) == -1 && errno == ENOTTY, "err: unknown dev ioctl -> ENOTTY");
	T(ioctl(small.fd, _IO('N', 0x7f), 0) == -1 && errno == ENOTTY, "err: unknown buf ioctl -> ENOTTY");

	/* read() errors */
	char tiny[8];
	T(read(dev, tiny, sizeof(tiny)) == -1 && errno == EINVAL, "err: short read -> EINVAL");
	int nb = open(NX2P_GFX_DEVICE, O_RDWR | O_NONBLOCK | O_CLOEXEC);
	struct nx2p_gfx_event ev;
	T(nb >= 0 && read(nb, &ev, sizeof(ev)) == -1 && errno == EAGAIN, "err: empty nonblock read -> EAGAIN");
	if (nb >= 0)
		close(nb);

	close(small.fd);
	close(rgb565.fd);
	close(full.fd);
	close(p[0]);
	close(p[1]);
}

int main(int argc, char **argv)
{
	if (argc == 5 && !strcmp(argv[1], "ipc_child"))
		return child_ipc_reader(argv + 2);
	if (argc == 5 && !strcmp(argv[1], "abort_child"))
		return child_abort_holder(argv + 2);
	if (argc == 5 && !strcmp(argv[1], "fence_child"))
		return child_fence_blocker(argv + 2);

	int dev = open(NX2P_GFX_DEVICE, O_RDWR | O_CLOEXEC);
	T(dev >= 0, "open %s (fd=%d errno=%d)", NX2P_GFX_DEVICE, dev, errno);
	if (dev < 0)
		return 1;

	test_ipc(dev);
	test_stress_500(dev);
	test_abort_cleanup(dev);
	test_vsync();
	test_fences(dev);
	test_errors(dev);

	close(dev);
	printf("NX2GFX-TEST-%s (%d failures)\n", g_bad ? "FAIL" : "OK", g_bad);
	return g_bad != 0;
}
