/* SPDX-License-Identifier: GPL-2.0-or-later
 * Guest lifecycle & resource test: munmap before close, fork with open binder,
 * client death mid-call, server death during 50 concurrent calls, 200 binder
 * threads, 4 MiB max allocation, 60 concurrent processes on 512 MiB kernel RAM,
 * and 200 process up/down cycles checking /proc/meminfo & binder_logs/stats.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include "binder_util.h"
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>

#define DEV_UNMAP  "/dev/binderfs/lc_unmap"
#define DEV_FORK   "/dev/binderfs/lc_fork"
#define DEV_CDIE   "/dev/binderfs/lc_cdie"
#define DEV_SDIE   "/dev/binderfs/lc_sdie"
#define DEV_THR    "/dev/binderfs/lc_thr"
#define DEV_CHURN  "/dev/binderfs/lc_churn"

#define RDY_UNMAP  "/tmp/b_lc_unmap.rdy"
#define GO_UNMAP   "/tmp/b_lc_unmap.go"
#define DONE_UNMAP "/tmp/b_lc_unmap.done"
#define RDY_FORK   "/tmp/b_lc_fork.rdy"
#define RDY_CDIE   "/tmp/b_lc_cdie.rdy"
#define RDY_SDIE   "/tmp/b_lc_sdie.rdy"
#define RDY_THR    "/tmp/b_lc_thr.rdy"
#define RDY_CHURN  "/tmp/b_lc_churn.rdy"

enum {
	CODE_PING = 1,
	CODE_SLOW = 2,
	CODE_HOLD = 3,
	CODE_STOP = 99,
};

static void create_dev(const char *name)
{
	int ctl = open(B_CTL, O_RDWR | O_CLOEXEC);
	if (ctl < 0)
		return;
	struct binderfs_device d;
	memset(&d, 0, sizeof(d));
	snprintf(d.name, sizeof(d.name), "%s", name);
	if (ioctl(ctl, BINDER_CTL_ADD, &d) < 0 && errno != EEXIST)
		B_CHECK(0, "BINDER_CTL_ADD %s", name);
	close(ctl);
}

/* Read LKL's real kernel /proc/meminfo via openat(proc_dirfd, "meminfo") so
 * dispatch.c's exact-path "/proc/meminfo" host-RAM override does not hide
 * LKL's own kernel page allocator counters. */
struct kmem_info {
	long total_kb;
	long free_kb;
	long slab_kb;
};

static struct kmem_info read_kmem(void)
{
	struct kmem_info ki = { -1, -1, -1 };
	int pdir = open("/proc", O_RDONLY | O_DIRECTORY);
	if (pdir < 0)
		return ki;
	int fd = openat(pdir, "meminfo", O_RDONLY);
	close(pdir);
	if (fd < 0)
		return ki;
	char buf[4096];
	ssize_t n = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	if (n <= 0)
		return ki;
	buf[n] = '\0';
	for (char *p = buf; p && *p; ) {
		char *nl = strchr(p, '\n');
		if (nl)
			*nl = '\0';
		sscanf(p, "MemTotal: %ld kB", &ki.total_kb);
		sscanf(p, "MemFree: %ld kB", &ki.free_kb);
		sscanf(p, "Slab: %ld kB", &ki.slab_kb);
		p = nl ? nl + 1 : NULL;
	}
	return ki;
}

static void print_buddyinfo(const char *tag)
{
	int fd = open("/proc/buddyinfo", O_RDONLY);
	if (fd < 0)
		return;
	char buf[512];
	ssize_t n = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	if (n > 0) {
		buf[n] = '\0';
		char *nl = strchr(buf, '\n');
		if (nl)
			*nl = '\0';
		printf("BUDDY %s: %s\n", tag, buf);
		fflush(stdout);
	}
}

/* Parse active counts (first number = live) from binder_logs/stats. */
struct b_obj_stats {
	long proc, thread, node, ref, death, txn, tcomp, freeze;
};

static struct b_obj_stats read_binder_stats(void)
{
	struct b_obj_stats s;
	memset(&s, 0, sizeof(s));
	FILE *f = fopen(B_FS_DIR "/binder_logs/stats", "r");
	if (!f)
		return s;
	char line[256];
	while (fgets(line, sizeof(line), f)) {
		long live = 0;
		if (sscanf(line, "proc: active %ld", &live) == 1)
			s.proc = live;
		else if (sscanf(line, "thread: active %ld", &live) == 1)
			s.thread = live;
		else if (sscanf(line, "node: active %ld", &live) == 1)
			s.node = live;
		else if (sscanf(line, "ref: active %ld", &live) == 1)
			s.ref = live;
		else if (sscanf(line, "death: active %ld", &live) == 1)
			s.death = live;
		else if (sscanf(line, "transaction: active %ld", &live) == 1)
			s.txn = live;
		else if (sscanf(line, "transaction_complete: active %ld", &live) == 1)
			s.tcomp = live;
		else if (sscanf(line, "freeze: active %ld", &live) == 1)
			s.freeze = live;
	}
	fclose(f);
	return s;
}

static int sync_ping(int fd, uint32_t code, uint32_t val, uint32_t *out_val, uint32_t *out_br)
{
	struct binder_transaction_data tr;
	memset(&tr, 0, sizeof(tr));
	tr.target.handle = 0;
	tr.code = code;
	tr.data_size = sizeof(val);
	tr.data.ptr.buffer = (binder_uintptr_t)(uintptr_t)&val;
	if (b_send_txn(fd, BC_TRANSACTION, &tr) < 0)
		return -1;
	uint8_t rbuf[1024];
	for (;;) {
		size_t rcons = 0;
		if (b_write_read(fd, NULL, 0, rbuf, sizeof(rbuf), NULL, &rcons) < 0)
			return -1;
		size_t off = 0;
		while (off + sizeof(uint32_t) <= rcons) {
			uint32_t cmd;
			memcpy(&cmd, rbuf + off, sizeof(cmd));
			off += sizeof(cmd);
			if (cmd == BR_NOOP || cmd == BR_TRANSACTION_COMPLETE || cmd == BR_SPAWN_LOOPER)
				continue;
			if (cmd == BR_REPLY) {
				struct binder_transaction_data rtr;
				memcpy(&rtr, rbuf + off, sizeof(rtr));
				off += sizeof(rtr);
				if (out_val && rtr.data_size >= sizeof(uint32_t))
					memcpy(out_val, (const void *)(uintptr_t)rtr.data.ptr.buffer,
					       sizeof(uint32_t));
				b_free_buffer(fd, rtr.data.ptr.buffer);
				if (out_br)
					*out_br = BR_REPLY;
				return 0;
			}
			if (cmd == BR_DEAD_REPLY || cmd == BR_FAILED_REPLY || cmd == BR_FROZEN_REPLY) {
				if (out_br)
					*out_br = cmd;
				return -1;
			}
			if (cmd == BR_INCREFS || cmd == BR_ACQUIRE || cmd == BR_RELEASE || cmd == BR_DECREFS) {
				struct binder_ptr_cookie pc;
				memcpy(&pc, rbuf + off, sizeof(pc));
				off += sizeof(pc);
				if (cmd == BR_INCREFS)
					b_send_ptr_cookie(fd, BC_INCREFS_DONE, pc.ptr, pc.cookie);
				else if (cmd == BR_ACQUIRE)
					b_send_ptr_cookie(fd, BC_ACQUIRE_DONE, pc.ptr, pc.cookie);
			}
		}
	}
}

/* ---- Child roles ---- */

static int role_unmap_srv(void)
{
	struct b_ctx c;
	if (b_open(&c, DEV_UNMAP, 64 * 1024) < 0)
		return 1;
	if (ioctl(c.fd, BINDER_SET_CONTEXT_MGR, 0) < 0)
		return 2;
	if (b_enter_looper(c.fd) < 0)
		return 3;
	b_touch_file(RDY_UNMAP);

	/* Serve exactly 1 ping, then munmap BEFORE close! */
	uint8_t rbuf[1024];
	int served = 0;
	while (!served) {
		size_t rcons = 0;
		if (b_write_read(c.fd, NULL, 0, rbuf, sizeof(rbuf), NULL, &rcons) < 0)
			return 4;
		size_t off = 0;
		while (off + sizeof(uint32_t) <= rcons) {
			uint32_t cmd;
			memcpy(&cmd, rbuf + off, sizeof(cmd));
			off += sizeof(cmd);
			if (cmd == BR_TRANSACTION) {
				struct binder_transaction_data tr;
				memcpy(&tr, rbuf + off, sizeof(tr));
				off += sizeof(tr);
				uint32_t ok = 123;
				struct binder_transaction_data rep;
				memset(&rep, 0, sizeof(rep));
				rep.data_size = sizeof(ok);
				rep.data.ptr.buffer = (binder_uintptr_t)(uintptr_t)&ok;
				b_send_txn(c.fd, BC_REPLY, &rep);
				b_free_buffer(c.fd, tr.data.ptr.buffer);
				served = 1;
			}
		}
	}

	/* Wait for coordinator to ask us to munmap while keeping fd open. */
	if (b_wait_file(GO_UNMAP, 5000) < 0)
		return 5;
	if (munmap(c.vm, c.vm_size) != 0)
		return 6;
	c.vm = NULL;
	/* Re-mapping the same fd after munmap must still return EBUSY. */
	void *again = mmap(NULL, 64 * 1024, PROT_READ, MAP_PRIVATE | MAP_NORESERVE, c.fd, 0);
	if (again != MAP_FAILED || errno != EBUSY)
		return 7;
	b_touch_file(DONE_UNMAP);
	/* Keep fd open briefly while client verifies BR_DEAD_REPLY, then close cleanly. */
	usleep(150000);
	close(c.fd);
	return 0;
}

static int role_fork_client(void)
{
	struct b_ctx c;
	if (b_open(&c, DEV_FORK, 64 * 1024) < 0)
		return 1;
	if (b_enter_looper(c.fd) < 0)
		return 2;
	for (uint32_t i = 0; i < 10; i++) {
		uint32_t out = 0, br = 0;
		if (sync_ping(c.fd, CODE_PING, i + 100, &out, &br) != 0 || out != i + 200)
			return 3;
	}
	uint32_t out = 0, br = 0;
	sync_ping(c.fd, CODE_STOP, 0, &out, &br);
	b_close(&c);
	return 0;
}

static int role_cdie_srv(void)
{
	struct b_ctx c;
	if (b_open(&c, DEV_CDIE, 64 * 1024) < 0)
		return 1;
	if (ioctl(c.fd, BINDER_SET_CONTEXT_MGR, 0) < 0)
		return 2;
	if (b_enter_looper(c.fd) < 0)
		return 3;
	b_touch_file(RDY_CDIE);

	uint8_t rbuf[1024];
	int running = 1;
	while (running) {
		size_t rcons = 0;
		if (b_write_read(c.fd, NULL, 0, rbuf, sizeof(rbuf), NULL, &rcons) < 0)
			break;
		size_t off = 0;
		while (off + sizeof(uint32_t) <= rcons) {
			uint32_t cmd;
			memcpy(&cmd, rbuf + off, sizeof(cmd));
			off += sizeof(cmd);
			if (cmd == BR_TRANSACTION) {
				struct binder_transaction_data tr;
				memcpy(&tr, rbuf + off, sizeof(tr));
				off += sizeof(tr);
				uint32_t val = 0;
				if (tr.data_size >= sizeof(val))
					memcpy(&val, (const void *)(uintptr_t)tr.data.ptr.buffer, sizeof(val));
				if (tr.code == CODE_SLOW) {
					b_touch_file("/tmp/b_lc_cdie.in");
					usleep(120000); /* client gets SIGKILLed during this sleep */
				}
				uint32_t rval = val + 1;
				struct binder_transaction_data rep;
				memset(&rep, 0, sizeof(rep));
				rep.data_size = sizeof(rval);
				rep.data.ptr.buffer = (binder_uintptr_t)(uintptr_t)&rval;
				b_send_txn(c.fd, BC_REPLY, &rep);
				b_free_buffer(c.fd, tr.data.ptr.buffer);
				if (tr.code == CODE_STOP)
					running = 0;
			}
		}
	}
	b_close(&c);
	return 0;
}

static int role_cdie_victim(void)
{
	struct b_ctx c;
	if (b_open(&c, DEV_CDIE, 64 * 1024) < 0)
		return 1;
	if (b_enter_looper(c.fd) < 0)
		return 2;
	uint32_t out = 0, br = 0;
	sync_ping(c.fd, CODE_SLOW, 55, &out, &br);
	b_close(&c);
	return 0;
}

static int role_sdie_srv(void)
{
	struct b_ctx c;
	if (b_open(&c, DEV_SDIE, 256 * 1024) < 0)
		return 1;
	if (ioctl(c.fd, BINDER_SET_CONTEXT_MGR, 0) < 0)
		return 2;
	if (b_enter_looper(c.fd) < 0)
		return 3;
	b_touch_file(RDY_SDIE);

	/* Receive first transaction without replying; remaining 49 stay queued on proc->todo
	 * until coordinator sends SIGKILL. */
	uint8_t rbuf[4096];
	for (;;) {
		size_t rcons = 0;
		if (b_write_read(c.fd, NULL, 0, rbuf, sizeof(rbuf), NULL, &rcons) < 0)
			break;
		size_t off = 0;
		while (off + sizeof(uint32_t) <= rcons) {
			uint32_t cmd;
			memcpy(&cmd, rbuf + off, sizeof(cmd));
			off += sizeof(cmd);
			if (cmd == BR_TRANSACTION) {
				for (;;)
					usleep(50000);
			} else if (cmd == BR_INCREFS || cmd == BR_ACQUIRE || cmd == BR_RELEASE || cmd == BR_DECREFS) {
				off += sizeof(struct binder_ptr_cookie);
			}
		}
	}
	return 0;
}

static int count_srv_open_txns(pid_t srv_pid)
{
	char path[128];
	snprintf(path, sizeof(path), "%s/binder_logs/proc/%d", B_FS_DIR, (int)srv_pid);
	FILE *f = fopen(path, "r");
	if (!f)
		return 0;
	int cnt = 0;
	char line[256];
	while (fgets(line, sizeof(line), f)) {
		if (strstr(line, "incoming transaction ") || strstr(line, "pending transaction "))
			cnt++;
	}
	fclose(f);
	return cnt;
}

struct sdie_arg {
	int fd;
	atomic_int *dead_cnt;
	atomic_int *done_cnt;
};

static void *sdie_client_thr(void *vp)
{
	struct sdie_arg *a = (struct sdie_arg *)vp;
	uint32_t out = 0, br = 0;
	sync_ping(a->fd, CODE_HOLD, 1, &out, &br);
	if (br == BR_DEAD_REPLY)
		atomic_fetch_add(a->dead_cnt, 1);
	atomic_fetch_add(a->done_cnt, 1);
	ioctl(a->fd, BINDER_THREAD_EXIT, 0);
	return NULL;
}

/* 200 binder threads server role */
struct thr200_ctx {
	int fd;
	atomic_int served;
	atomic_int waiting;
};

static void *thr200_worker(void *vp)
{
	struct thr200_ctx *ctx = (struct thr200_ctx *)vp;
	b_enter_looper(ctx->fd);
	atomic_fetch_add(&ctx->waiting, 1);
	uint8_t rbuf[1024];
	int done = 0;
	while (!done) {
		size_t rcons = 0;
		if (b_write_read(ctx->fd, NULL, 0, rbuf, sizeof(rbuf), NULL, &rcons) < 0)
			break;
		size_t off = 0;
		while (off + sizeof(uint32_t) <= rcons) {
			uint32_t cmd;
			memcpy(&cmd, rbuf + off, sizeof(cmd));
			off += sizeof(cmd);
			if (cmd == BR_TRANSACTION) {
				struct binder_transaction_data tr;
				memcpy(&tr, rbuf + off, sizeof(tr));
				off += sizeof(tr);
				uint32_t v = 0;
				if (tr.data_size >= sizeof(v))
					memcpy(&v, (const void *)(uintptr_t)tr.data.ptr.buffer, sizeof(v));
				v += 1000;
				struct binder_transaction_data rep;
				memset(&rep, 0, sizeof(rep));
				rep.data_size = sizeof(v);
				rep.data.ptr.buffer = (binder_uintptr_t)(uintptr_t)&v;
				b_send_txn(ctx->fd, BC_REPLY, &rep);
				b_free_buffer(ctx->fd, tr.data.ptr.buffer);
				atomic_fetch_add(&ctx->served, 1);
				done = 1;
			}
		}
	}
	ioctl(ctx->fd, BINDER_THREAD_EXIT, 0);
	return NULL;
}

static int role_thr200_srv(void)
{
	struct b_ctx c;
	if (b_open(&c, DEV_THR, 512 * 1024) < 0)
		return 1;
	uint32_t max_t = 200;
	ioctl(c.fd, BINDER_SET_MAX_THREADS, &max_t);
	if (ioctl(c.fd, BINDER_SET_CONTEXT_MGR, 0) < 0)
		return 2;

	struct thr200_ctx ctx = { .fd = c.fd, .served = 0, .waiting = 0 };
	pthread_t tids[200];
	pthread_attr_t attr;
	pthread_attr_init(&attr);
	pthread_attr_setstacksize(&attr, 64 * 1024);
	int created = 0;
	for (int i = 0; i < 200; i++) {
		if (pthread_create(&tids[i], &attr, thr200_worker, &ctx) == 0)
			created++;
		else
			break;
	}
	pthread_attr_destroy(&attr);
	if (created != 200)
		return 3;
	/* Wait until at least 50 threads are actively blocked in BINDER_WRITE_READ. */
	for (int w = 0; w < 5000 && atomic_load(&ctx.waiting) < 50; w++)
		usleep(1000);
	b_touch_file(RDY_THR);

	for (int i = 0; i < 200; i++)
		pthread_join(tids[i], NULL);
	int ok = (atomic_load(&ctx.served) == 200);
	b_close(&c);
	return ok ? 0 : 4;
}

static int role_churn_srv(void)
{
	struct b_ctx c;
	if (b_open(&c, DEV_CHURN, B_VM_SIZE) < 0)
		return 1;
	if (ioctl(c.fd, BINDER_SET_CONTEXT_MGR, 0) < 0)
		return 2;
	if (b_enter_looper(c.fd) < 0)
		return 3;
	b_touch_file(RDY_CHURN);

	uint8_t rbuf[1024];
	int running = 1;
	while (running) {
		size_t rcons = 0;
		if (b_write_read(c.fd, NULL, 0, rbuf, sizeof(rbuf), NULL, &rcons) < 0)
			break;
		size_t off = 0;
		while (off + sizeof(uint32_t) <= rcons) {
			uint32_t cmd;
			memcpy(&cmd, rbuf + off, sizeof(cmd));
			off += sizeof(cmd);
			if (cmd == BR_TRANSACTION) {
				struct binder_transaction_data tr;
				memcpy(&tr, rbuf + off, sizeof(tr));
				off += sizeof(tr);
				uint32_t v = 0;
				if (tr.data_size >= sizeof(v))
					memcpy(&v, (const void *)(uintptr_t)tr.data.ptr.buffer, sizeof(v));
				v ^= 0x55aaU;
				struct binder_transaction_data rep;
				memset(&rep, 0, sizeof(rep));
				rep.data_size = sizeof(v);
				rep.data.ptr.buffer = (binder_uintptr_t)(uintptr_t)&v;
				b_send_txn(c.fd, BC_REPLY, &rep);
				b_free_buffer(c.fd, tr.data.ptr.buffer);
				if (tr.code == CODE_STOP)
					running = 0;
			}
		}
	}
	b_close(&c);
	return 0;
}

static int role_churn_one(const char *mode)
{
	struct b_ctx c;
	if (b_open(&c, DEV_CHURN, B_VM_SIZE) < 0)
		return 1;
	if (b_enter_looper(c.fd) < 0)
		return 2;
	uint32_t out = 0, br = 0;
	if (sync_ping(c.fd, CODE_PING, 0x1234U, &out, &br) != 0 || out != (0x1234U ^ 0x55aaU))
		return 3;
	if (mode && strcmp(mode, "abrupt") == 0)
		_exit(0); /* exit without munmap or close to exercise kernel cleanup */
	b_close(&c);
	return 0;
}

static int role_hold60(const char *id_str)
{
	struct b_ctx c;
	if (b_open(&c, B_DEV, B_VM_SIZE) < 0)
		return 1;
	char rdy[64];
	snprintf(rdy, sizeof(rdy), "/tmp/b_h60_%s.rdy", id_str);
	b_touch_file(rdy);
	b_wait_file("/tmp/b_h60.go", 30000);
	b_close(&c);
	return 0;
}

int main(int argc, char **argv)
{
	if (argc >= 2) {
		if (strcmp(argv[1], "--unmap-srv") == 0)
			return role_unmap_srv();
		if (strcmp(argv[1], "--fork-cli") == 0)
			return role_fork_client();
		if (strcmp(argv[1], "--cdie-srv") == 0)
			return role_cdie_srv();
		if (strcmp(argv[1], "--cdie-vic") == 0)
			return role_cdie_victim();
		if (strcmp(argv[1], "--sdie-srv") == 0)
			return role_sdie_srv();
		if (strcmp(argv[1], "--thr200-srv") == 0)
			return role_thr200_srv();
		if (strcmp(argv[1], "--churn-srv") == 0)
			return role_churn_srv();
		if (strcmp(argv[1], "--churn-one") == 0)
			return role_churn_one(argc >= 3 ? argv[2] : "clean");
		if (strcmp(argv[1], "--hold60") == 0)
			return role_hold60(argc >= 3 ? argv[2] : "0");
	}

	printf("TEST binder_lifecycle: munmap<close, fork, client/server death (50 open), "
	       "200 threads, 4MiB, 60 procs, 200 churn\n");
	fflush(stdout);
	B_CHECK(b_mount_binderfs() == 0, "mount binderfs");
	create_dev("lc_unmap");
	create_dev("lc_fork");
	create_dev("lc_cdie");
	create_dev("lc_sdie");
	create_dev("lc_thr");
	create_dev("lc_churn");

	/* 1. munmap before close */
	{
		unlink(RDY_UNMAP);
		unlink(GO_UNMAP);
		unlink(DONE_UNMAP);
		pid_t srv = b_spawn(argv[0], "--unmap-srv", NULL, NULL);
		B_CHECK(srv > 0 && b_wait_file(RDY_UNMAP, 5000) == 0, "unmap server ready");
		struct b_ctx c;
		B_CHECK(b_open(&c, DEV_UNMAP, 64 * 1024) == 0, "unmap test client open");
		B_CHECK(b_enter_looper(c.fd) == 0, "enter looper");
		uint32_t out = 0, br = 0;
		B_CHECK(sync_ping(c.fd, CODE_PING, 1, &out, &br) == 0 && out == 123,
			"ping before server munmap succeeds");
		b_touch_file(GO_UNMAP);
		B_CHECK(b_wait_file(DONE_UNMAP, 5000) == 0, "server completed munmap + EBUSY check");
		br = 0;
		B_CHECK(sync_ping(c.fd, CODE_PING, 2, &out, &br) < 0 && br == BR_DEAD_REPLY,
			"ping after server munmap (fd still open) returns BR_DEAD_REPLY (br=0x%x)", br);
		b_close(&c);
		B_CHECK(b_wait_ok(srv) == 0, "unmap server exited cleanly");
	}

	/* 2. fork with open binder */
	{
		struct b_ctx p;
		B_CHECK(b_open(&p, DEV_FORK, 64 * 1024) == 0, "fork parent open+mmap");
		B_CHECK(ioctl(p.fd, BINDER_SET_CONTEXT_MGR, 0) == 0, "fork parent ctxmgr");
		B_CHECK(b_enter_looper(p.fd) == 0, "fork parent enter looper");

		pid_t child = fork();
		if (child == 0) {
			/* Child inherits open binder fd: mmap MUST fail with EINVAL. */
			void *m = mmap(NULL, 64 * 1024, PROT_READ, MAP_PRIVATE | MAP_NORESERVE, p.fd, 0);
			int mmap_ok = (m == MAP_FAILED && errno == EINVAL);
			/* Child munmap + close must NOT break parent's mapping or binder_proc. */
			munmap(p.vm, p.vm_size);
			close(p.fd);
			_exit(mmap_ok ? 0 : 11);
		}
		B_CHECK(child > 0 && b_wait_ok(child) == 0,
			"fork child rejected mmap(EINVAL) and closed inherited fd cleanly");

		/* Now spawn a real exec'd client and serve 10 calls to prove parent is intact! */
		pid_t cli = b_spawn(argv[0], "--fork-cli", NULL, NULL);
		B_CHECK(cli > 0, "spawn post-fork client");
		int served = 0;
		uint8_t rbuf[1024];
		int running = 1;
		while (running) {
			size_t rcons = 0;
			if (b_write_read(p.fd, NULL, 0, rbuf, sizeof(rbuf), NULL, &rcons) < 0)
				break;
			size_t off = 0;
			while (off + sizeof(uint32_t) <= rcons) {
				uint32_t cmd;
				memcpy(&cmd, rbuf + off, sizeof(cmd));
				off += sizeof(cmd);
				if (cmd == BR_TRANSACTION) {
					struct binder_transaction_data tr;
					memcpy(&tr, rbuf + off, sizeof(tr));
					off += sizeof(tr);
					uint32_t v = 0;
					if (tr.data_size >= sizeof(v))
						memcpy(&v, (const void *)(uintptr_t)tr.data.ptr.buffer, sizeof(v));
					v += 100;
					struct binder_transaction_data rep;
					memset(&rep, 0, sizeof(rep));
					rep.data_size = sizeof(v);
					rep.data.ptr.buffer = (binder_uintptr_t)(uintptr_t)&v;
					b_send_txn(p.fd, BC_REPLY, &rep);
					b_free_buffer(p.fd, tr.data.ptr.buffer);
					if (tr.code == CODE_STOP)
						running = 0;
					else
						served++;
				}
			}
		}
		B_CHECK(served == 10 && b_wait_ok(cli) == 0,
			"parent served 10 calls after fork child closed fd (served=%d)", served);
		b_close(&p);
	}

	/* 3. Client death mid-call */
	{
		unlink(RDY_CDIE);
		unlink("/tmp/b_lc_cdie.in");
		pid_t srv = b_spawn(argv[0], "--cdie-srv", NULL, NULL);
		B_CHECK(srv > 0 && b_wait_file(RDY_CDIE, 5000) == 0, "client-death server ready");
		pid_t vic = b_spawn(argv[0], "--cdie-vic", NULL, NULL);
		B_CHECK(vic > 0 && b_wait_file("/tmp/b_lc_cdie.in", 5000) == 0, "victim call arrived at server");
		B_CHECK(kill(vic, SIGKILL) == 0, "SIGKILL victim client mid-call");
		int st = 0;
		waitpid(vic, &st, 0);

		/* Server must survive and serve 5 normal calls afterwards. */
		struct b_ctx c;
		B_CHECK(b_open(&c, DEV_CDIE, 64 * 1024) == 0, "post-client-death client open");
		B_CHECK(b_enter_looper(c.fd) == 0, "enter looper");
		int ok = 0;
		for (uint32_t i = 0; i < 5; i++) {
			uint32_t out = 0, br = 0;
			if (sync_ping(c.fd, CODE_PING, i, &out, &br) == 0 && out == i + 1)
				ok++;
		}
		B_CHECK(ok == 5, "server survived client SIGKILL and served %d/5 calls", ok);
		uint32_t out = 0, br = 0;
		sync_ping(c.fd, CODE_STOP, 0, &out, &br);
		b_close(&c);
		B_CHECK(b_wait_ok(srv) == 0, "client-death server exited cleanly");
	}

	/* 4. Single 4 MiB max allocation (MAX_PAGE_ORDER=10) + 60 concurrent processes on 512 MiB
	 * Run BEFORE the multi-threaded tests so idle M:N workers do not count against mkw's 128-thread cap. */
	{
		struct b_ctx big;
		B_CHECK(b_open(&big, B_DEV, 4 * 1024 * 1024) == 0, "4 MiB (SZ_4M) contiguous binder mmap");
		if (big.vm) {
			const uint8_t *p = (const uint8_t *)big.vm;
			B_CHECK(p[0] == 0 && p[4 * 1024 * 1024 - 1] == 0, "4 MiB buffer zeroed start to end");
		}
		b_close(&big);
		usleep(50000);

		struct kmem_info m0 = read_kmem();
		print_buddyinfo("before_60procs");
		unlink("/tmp/b_h60.go");

		pid_t pids[60];
		int n60 = 0;
		for (int i = 0; i < 60; i++) {
			char id[16], rdy[64];
			snprintf(id, sizeof(id), "%d", i);
			snprintf(rdy, sizeof(rdy), "/tmp/b_h60_%d.rdy", i);
			unlink(rdy);
			pids[i] = b_spawn(argv[0], "--hold60", id, NULL);
			if (pids[i] > 0)
				n60++;
		}
		int rdy60 = 0;
		for (int i = 0; i < n60; i++) {
			char rdy[64];
			snprintf(rdy, sizeof(rdy), "/tmp/b_h60_%d.rdy", i);
			if (b_wait_file(rdy, 15000) == 0)
				rdy60++;
		}
		struct kmem_info m_peak = read_kmem();
		print_buddyinfo("during_60procs");
		b_touch_file("/tmp/b_h60.go");
		int exited60 = 0;
		for (int i = 0; i < n60; i++) {
			if (b_wait_ok(pids[i]) == 0)
				exited60++;
		}
		usleep(120000);
		struct kmem_info m_after = read_kmem();
		print_buddyinfo("after_60procs");
		long used_kb = m0.free_kb - m_peak.free_kb;
		long leak_kb = m0.free_kb - m_after.free_kb;
		printf("MEM60 total=%ld kB before_free=%ld kB peak_free=%ld kB used=%ld kB after_free=%ld kB delta=%ld kB\n",
		       m0.total_kb, m0.free_kb, m_peak.free_kb, used_kb, m_after.free_kb, leak_kb);
		fflush(stdout);
		B_CHECK(n60 == 60 && rdy60 == 60 && exited60 == 60,
			"60 concurrent processes with 1MiB-8KiB buffers (spawn=%d rdy=%d exit=%d)",
			n60, rdy60, exited60);
		B_CHECK(used_kb >= 55000 && used_kb <= 80000,
			"60-process peak kernel RAM ~60 MiB (used=%ld kB)", used_kb);
		B_CHECK(leak_kb < 4096, "60-process kernel memory reclaimed (delta=%ld kB)", leak_kb);
	}

	/* 5. Server death during 50 concurrent open sync calls */
	{
		unlink(RDY_SDIE);
		pid_t srv = b_spawn(argv[0], "--sdie-srv", NULL, NULL);
		B_CHECK(srv > 0 && b_wait_file(RDY_SDIE, 5000) == 0, "server-death server ready");

		struct b_ctx c;
		B_CHECK(b_open(&c, DEV_SDIE, 256 * 1024) == 0, "server-death client open");
		atomic_int dead_cnt = 0, done_cnt = 0;
		struct sdie_arg arg = { .fd = c.fd, .dead_cnt = &dead_cnt, .done_cnt = &done_cnt };
		pthread_t tids[50];
		pthread_attr_t attr;
		pthread_attr_init(&attr);
		pthread_attr_setstacksize(&attr, 64 * 1024);
		int spawned = 0;
		for (int i = 0; i < 50; i++) {
			if (pthread_create(&tids[i], &attr, sdie_client_thr, &arg) == 0)
				spawned++;
		}
		pthread_attr_destroy(&attr);
		B_CHECK(spawned == 50, "spawned 50 concurrent client threads (%d/50)", spawned);
		int open_txns = 0;
		for (int w = 0; w < 500; w++) {
			open_txns = count_srv_open_txns(srv);
			if (open_txns >= 50)
				break;
			usleep(10000);
		}
		B_CHECK(open_txns >= 50, "all 50 sync calls open in server (%d/50)", open_txns);

		uint64_t t0 = b_now_ns();
		B_CHECK(kill(srv, SIGKILL) == 0, "SIGKILL server with 50 open sync calls");
		for (int i = 0; i < spawned; i++)
			pthread_join(tids[i], NULL);
		double dt_ms = (b_now_ns() - t0) / 1e6;
		int st = 0;
		waitpid(srv, &st, 0);
		b_close(&c);
		B_CHECK(atomic_load(&dead_cnt) == 50 && atomic_load(&done_cnt) == 50,
			"all 50 open calls woke with BR_DEAD_REPLY (dead=%d done=%d in %.1f ms)",
			atomic_load(&dead_cnt), atomic_load(&done_cnt), dt_ms);
	}

	/* 6. 200 Binder threads serving 200 calls */
	{
		unlink(RDY_THR);
		pid_t srv = b_spawn(argv[0], "--thr200-srv", NULL, NULL);
		B_CHECK(srv > 0 && b_wait_file(RDY_THR, 8000) == 0, "200-thread server ready");
		struct b_ctx c;
		B_CHECK(b_open(&c, DEV_THR, 256 * 1024) == 0, "200-thread client open");
		B_CHECK(b_enter_looper(c.fd) == 0, "enter looper");
		struct b_lat lat200;
		b_lat_init(&lat200, 200);
		int ok = 0;
		for (uint32_t i = 0; i < 200; i++) {
			uint32_t out = 0, br = 0;
			uint64_t t0 = b_now_ns();
			if (sync_ping(c.fd, CODE_PING, i, &out, &br) == 0 && out == i + 1000)
				ok++;
			b_lat_add(&lat200, b_now_ns() - t0);
		}
		b_close(&c);
		B_CHECK(ok == 200 && b_wait_ok(srv) == 0, "200 binder threads served %d/200 calls", ok);
		b_lat_print("threads_200_calls", &lat200);
		b_lat_free(&lat200);
	}

	/* 7. 200 process up/down cycles without kernel memory or binder object leak */
	{
		unlink(RDY_CHURN);
		pid_t srv = b_spawn(argv[0], "--churn-srv", NULL, NULL);
		B_CHECK(srv > 0 && b_wait_file(RDY_CHURN, 5000) == 0, "churn server ready");
		usleep(50000);

		/* Warm up 5 cycles to stabilize slab/dentry caches before baseline snapshot. */
		for (int i = 0; i < 5; i++) {
			pid_t p = b_spawn(argv[0], "--churn-one", "clean", NULL);
			B_CHECK(p > 0 && b_wait_ok(p) == 0, "warmup churn %d", i);
		}
		usleep(80000);

		struct kmem_info k_before = read_kmem();
		struct b_obj_stats s_before = read_binder_stats();

		struct b_lat lat_churn;
		b_lat_init(&lat_churn, 200);
		int ok200 = 0;
		for (int i = 0; i < 200; i++) {
			const char *mode = (i & 1) ? "abrupt" : "clean";
			uint64_t t0 = b_now_ns();
			pid_t p = b_spawn(argv[0], "--churn-one", mode, NULL);
			if (p > 0 && b_wait_ok(p) == 0)
				ok200++;
			b_lat_add(&lat_churn, b_now_ns() - t0);
		}
		usleep(120000); /* allow binder_deferred_work to release last proc */

		struct kmem_info k_after = read_kmem();
		struct b_obj_stats s_after = read_binder_stats();

		long mem_delta_kb = k_before.free_kb - k_after.free_kb;
		printf("CHURN200 mem_before=%ld kB mem_after=%ld kB delta=%ld kB slab_before=%ld slab_after=%ld\n",
		       k_before.free_kb, k_after.free_kb, mem_delta_kb, k_before.slab_kb, k_after.slab_kb);
		printf("STATS before: proc=%ld thr=%ld node=%ld ref=%ld death=%ld txn=%ld tcomp=%ld frz=%ld\n",
		       s_before.proc, s_before.thread, s_before.node, s_before.ref,
		       s_before.death, s_before.txn, s_before.tcomp, s_before.freeze);
		printf("STATS after : proc=%ld thr=%ld node=%ld ref=%ld death=%ld txn=%ld tcomp=%ld frz=%ld\n",
		       s_after.proc, s_after.thread, s_after.node, s_after.ref,
		       s_after.death, s_after.txn, s_after.tcomp, s_after.freeze);
		fflush(stdout);

		B_CHECK(ok200 == 200, "200 process up/down cycles (%d/200 ok)", ok200);
		B_CHECK(mem_delta_kb < 2048, "no kernel memory leak after 200 cycles (delta=%ld kB)", mem_delta_kb);
		B_CHECK(s_after.proc == s_before.proc && s_after.thread == s_before.thread &&
			s_after.node == s_before.node && s_after.ref == s_before.ref &&
			s_after.death == s_before.death && s_after.txn == s_before.txn &&
			s_after.tcomp == s_before.tcomp && s_after.freeze == s_before.freeze,
			"binder_logs/stats active object counts unchanged after 200 cycles");

		/* Stop churn server cleanly */
		struct b_ctx stopc;
		if (b_open(&stopc, DEV_CHURN, 64 * 1024) == 0) {
			b_enter_looper(stopc.fd);
			uint32_t out = 0, br = 0;
			sync_ping(stopc.fd, CODE_STOP, 0, &out, &br);
			b_close(&stopc);
		}
		B_CHECK(b_wait_ok(srv) == 0, "churn server exited cleanly");
		b_lat_print("churn_200_proc_cycles", &lat_churn);
		b_lat_free(&lat_churn);
	}

	B_REPORT("binder_lifecycle");
	return b_fails ? 1 : 0;
}
