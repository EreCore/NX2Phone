/* SPDX-License-Identifier: GPL-2.0-or-later
 * A service whose threads wait in binder starts other programs, as vold and
 * installd do: fork() in a process with threads has to stop them all, and one
 * that waits in the kernel for a call may stay there without end. Meanwhile a
 * client calls the service all the time, so its threads also come back in the
 * middle of a fork: every answer has to be right.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>

#include "binder_util.h"

#define DEV B_FS_DIR "/binder"
#define THREADS 3
#define READY "/tmp/binder_fork.ready"
enum { CODE_ADD = 0x4e01 };

static struct b_ctx service;
static volatile uint32_t answered;

static void *looper(void *arg)
{
	uint8_t buf[256];
	(void)arg;
	b_enter_looper(service.fd);
	for (;;) {
		size_t got = 0;
		if (b_write_read(service.fd, NULL, 0, buf, sizeof(buf), NULL, &got) < 0)
			return NULL;
		for (size_t o = 0; o + 4 <= got;) {
			uint32_t cmd;
			memcpy(&cmd, buf + o, 4);
			o += 4;
			if (cmd == BR_TRANSACTION) {
				struct binder_transaction_data tr, rep = { 0 };
				uint32_t in[64], sum = 0;
				memcpy(&tr, buf + o, sizeof(tr));
				size_t n = tr.data_size < sizeof(in) ? tr.data_size : sizeof(in);
				memcpy(in, (const void *)(uintptr_t)tr.data.ptr.buffer, n);
				for (size_t i = 0; i < n / 4; i++)
					sum += in[i];
				b_free_buffer(service.fd, tr.data.ptr.buffer);
				rep.data_size = sizeof(sum);
				rep.data.ptr.buffer = (binder_uintptr_t)(uintptr_t)&sum;
				b_send_txn(service.fd, BC_REPLY, &rep);
				__atomic_fetch_add(&answered, 1, __ATOMIC_RELAXED);
			}
			o += _IOC_SIZE(cmd);
		}
	}
}

/* sends 64 numbers and wants their sum, until it is ended */
static int client(void)
{
	struct b_ctx c;
	uint32_t round = 1;
	if (b_open(&c, DEV, 128 * 1024))
		return 2;
	for (;; round++) {
		struct __attribute__((packed)) { uint32_t cmd; struct binder_transaction_data tr; } m = { .cmd = BC_TRANSACTION };
		uint32_t out[64], want = 0;
		uint8_t buf[256];
		for (int i = 0; i < 64; i++)
			want += out[i] = round * 2654435761u + (uint32_t)i;
		m.tr.code = CODE_ADD;
		m.tr.data_size = sizeof(out);
		m.tr.data.ptr.buffer = (binder_uintptr_t)(uintptr_t)out;
		const void *say = &m;   /* the call and the wait for its answer in one ioctl, as libbinder does it */
		size_t len = sizeof(m);
		for (int done = 0; !done;) {
			size_t got = 0;
			if (b_write_read(c.fd, say, len, buf, sizeof(buf), NULL, &got) < 0)
				return 3;
			len = 0;
			for (size_t o = 0; o + 4 <= got;) {
				uint32_t cmd;
				memcpy(&cmd, buf + o, 4);
				o += 4;
				if (cmd == BR_REPLY) {
					struct binder_transaction_data r;
					uint32_t sum = 0;
					memcpy(&r, buf + o, sizeof(r));
					memcpy(&sum, (const void *)(uintptr_t)r.data.ptr.buffer, 4);
					b_free_buffer(c.fd, r.data.ptr.buffer);
					if (r.data_size != 4 || sum != want)
						return 4;
					done = 1;
				} else if (cmd == BR_DEAD_REPLY || cmd == BR_FAILED_REPLY) {
					return 5;
				}
				o += _IOC_SIZE(cmd);
			}
		}
		if (round == 1)
			b_touch_file(READY);
	}
}

int main(int argc, char **argv)
{
	if (argc > 1 && !strcmp(argv[1], "end"))
		return 7;
	if (argc > 1 && !strcmp(argv[1], "client"))
		return client();
	pthread_t t[THREADS];
	unlink(READY);
	B_CHECK(b_mount_binderfs() == 0, "binderfs");
	B_CHECK(b_open(&service, DEV, 256 * 1024) == 0, "open %s", DEV);
	B_CHECK(ioctl(service.fd, BINDER_SET_CONTEXT_MGR, 0) == 0, "context manager");
	for (int i = 0; i < THREADS; i++)
		B_CHECK(!pthread_create(&t[i], NULL, looper, NULL), "thread %d", i);
	usleep(50000);

	/* The runtime splits a call that writes and reads. Seen from here it has to
	 * be one: a thread's first call comes back although there is nothing to read,
	 * and a buffer that is partly filled already is no error. */
	struct b_ctx own;
	uint32_t enter = BC_ENTER_LOOPER, leave = BC_EXIT_LOOPER, in[64] = { 0 };
	B_CHECK(b_open_flags(&own, DEV, 128 * 1024, O_RDWR | O_CLOEXEC, MAP_PRIVATE) == 0, "open once more");
	struct binder_write_read bwr = { .write_size = 4, .write_buffer = (binder_uintptr_t)(uintptr_t)&enter,
					 .read_size = sizeof(in), .read_buffer = (binder_uintptr_t)(uintptr_t)in };
	uint64_t t1 = b_now_ns();
	B_CHECK(ioctl(own.fd, BINDER_WRITE_READ, &bwr) == 0, "first call: %s", strerror(errno));
	B_CHECK(b_now_ns() - t1 < 1000000000ULL, "the first call waited");
	B_CHECK(bwr.write_consumed == 4 && bwr.read_consumed >= 4 && (in[0] == BR_NOOP || in[0] == BR_SPAWN_LOOPER),
		"first call: %llu written, %llu read, %#x", (unsigned long long)bwr.write_consumed, (unsigned long long)bwr.read_consumed, in[0]);
	B_CHECK(fcntl(own.fd, F_SETFL, fcntl(own.fd, F_GETFL) | O_NONBLOCK) == 0, "nonblock");
	in[0] = BR_NOOP;
	in[1] = 0x5a5a5a5a;
	bwr = (struct binder_write_read){ .write_size = 4, .write_buffer = (binder_uintptr_t)(uintptr_t)&leave,
					  .read_size = sizeof(in), .read_consumed = 4, .read_buffer = (binder_uintptr_t)(uintptr_t)in };
	int e = ioctl(own.fd, BINDER_WRITE_READ, &bwr) ? errno : 0;
	B_CHECK(e == EAGAIN && bwr.write_consumed == 4, "partly filled buffer: errno %d, %llu written", e, (unsigned long long)bwr.write_consumed);
	B_CHECK(in[0] == BR_NOOP && in[1] == 0x5a5a5a5a, "partly filled buffer: %#x %#x", in[0], in[1]);
	b_close(&own);

	/* first nobody calls: the threads would wait for ever */
	uint64_t worst = 0;
	for (int i = 0; i < 20; i++) {
		uint64_t t0 = b_now_ns();
		pid_t p = b_spawn(argv[0], "end", NULL, NULL);
		int st = 0;
		B_CHECK(p > 0, "fork %d without a caller: %s", i, strerror(errno));
		B_CHECK(p > 0 && waitpid(p, &st, 0) == p && WIFEXITED(st) && WEXITSTATUS(st) == 7, "status %#x", st);
		if (b_now_ns() - t0 > worst)
			worst = b_now_ns() - t0;
	}
	printf("VALUE fork_with_waiting_threads_us=%llu (the slowest of 20)\n", (unsigned long long)worst / 1000);
	B_CHECK(worst < 1000000000ULL, "a start took %llu ms", (unsigned long long)worst / 1000000);

	/* then under load, and with children that stay a while in this memory */
	pid_t client = b_spawn(argv[0], "client", NULL, NULL);
	B_CHECK(client > 0 && b_wait_file(READY, 10000) == 0, "client");
	static volatile int mine = 1;
	for (int i = 0; i < 40; i++) {
		int up[2], st = 0;
		char c = 0;
		B_CHECK(!pipe(up), "pipe");
		pid_t p = fork();
		if (!p) {
			mine = 100 + i;   /* not to be seen by the service */
			if (i & 1) {
				(void)!write(up[1], "x", 1);
				usleep(2000);
				_exit(mine == 100 + i ? 9 : 10);
			}
			execl(argv[0], argv[0], "end", (char *)NULL);
			_exit(127);
		}
		close(up[1]);
		B_CHECK(p > 0, "fork %d under load: %s", i, strerror(errno));
		if (i & 1)
			B_CHECK(read(up[0], &c, 1) == 1 && c == 'x', "word of the child");
		close(up[0]);
		B_CHECK(p > 0 && waitpid(p, &st, 0) == p && WIFEXITED(st) && WEXITSTATUS(st) == (i & 1 ? 9 : 7), "child %d: status %#x", i, st);
		B_CHECK(mine == 1, "memory of the child came through: %d", mine);
	}
	uint32_t before = answered;
	usleep(200000);
	B_CHECK(answered > before, "the service answers no more (%u)", before);
	int st = 0;
	B_CHECK(waitpid(client, &st, WNOHANG) == 0, "client ended: status %#x", st);
	kill(client, SIGKILL);
	waitpid(client, &st, 0);
	printf("binder_fork: %u answers, %d of %d wrong\n", answered, b_fails, b_checks);
	fflush(stdout);
	_exit(b_fails != 0);
}
