/* SPDX-License-Identifier: GPL-2.0-or-later
 * Guest error-path test: buffer full (-ENOSPC), bad offsets, bad object sizes,
 * truncated commands, bad mmap flags, and invalid pointers (-EFAULT) without crash.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include "binder_util.h"

#define ERR_READY "/tmp/b_err_srv.ready"

enum {
	CODE_ECHO = 1,
	CODE_STOP = 99,
};

static int server_run(void)
{
	struct b_ctx c;
	/* 64 KiB receive buffer so buffer-full tests trigger predictably. */
	if (b_open(&c, B_DEV, 64 * 1024) < 0)
		return 1;
	if (ioctl(c.fd, BINDER_SET_CONTEXT_MGR, 0) < 0)
		return 2;
	if (b_enter_looper(c.fd) < 0)
		return 3;
	b_touch_file(ERR_READY);

	uint8_t rbuf[4096];
	int running = 1;
	while (running) {
		size_t rcons = 0;
		if (b_write_read(c.fd, NULL, 0, rbuf, sizeof(rbuf), NULL, &rcons) < 0)
			break;
		size_t off = 0;
		while (off < rcons) {
			uint32_t cmd;
			memcpy(&cmd, rbuf + off, sizeof(cmd));
			off += sizeof(cmd);
			if (cmd == BR_TRANSACTION) {
				struct binder_transaction_data tr;
				memcpy(&tr, rbuf + off, sizeof(tr));
				off += sizeof(tr);
				struct binder_transaction_data rep;
				memset(&rep, 0, sizeof(rep));
				uint32_t val = 77;
				if (tr.code == CODE_ECHO) {
					rep.data_size = sizeof(val);
					rep.data.ptr.buffer = (binder_uintptr_t)(uintptr_t)&val;
					b_send_txn(c.fd, BC_REPLY, &rep);
				} else if (tr.code == CODE_STOP) {
					rep.data_size = sizeof(val);
					rep.data.ptr.buffer = (binder_uintptr_t)(uintptr_t)&val;
					b_send_txn(c.fd, BC_REPLY, &rep);
					running = 0;
				}
				b_free_buffer(c.fd, tr.data.ptr.buffer);
			} else if (cmd == BR_INCREFS || cmd == BR_ACQUIRE || cmd == BR_RELEASE || cmd == BR_DECREFS) {
				struct binder_ptr_cookie pc;
				memcpy(&pc, rbuf + off, sizeof(pc));
				off += sizeof(pc);
				if (cmd == BR_INCREFS)
					b_send_ptr_cookie(c.fd, BC_INCREFS_DONE, pc.ptr, pc.cookie);
				else if (cmd == BR_ACQUIRE)
					b_send_ptr_cookie(c.fd, BC_ACQUIRE_DONE, pc.ptr, pc.cookie);
			}
		}
	}
	b_close(&c);
	return 0;
}

static int send_and_get_error(int fd, uint32_t bc_cmd, const void *tr_buf, size_t tr_len,
			      uint32_t *out_br, int32_t *out_param)
{
	uint8_t wbuf[sizeof(uint32_t) + sizeof(struct binder_transaction_data_sg)];
	memcpy(wbuf, &bc_cmd, sizeof(bc_cmd));
	memcpy(wbuf + sizeof(bc_cmd), tr_buf, tr_len);

	uint8_t rbuf[512];
	size_t rcons = 0;
	if (b_write_read(fd, wbuf, sizeof(bc_cmd) + tr_len, rbuf, sizeof(rbuf), NULL, &rcons) < 0)
		return -1;
	*out_br = 0;
	*out_param = 0;
	size_t off = 0;
	while (off + sizeof(uint32_t) <= rcons) {
		uint32_t cmd;
		memcpy(&cmd, rbuf + off, sizeof(cmd));
		off += sizeof(cmd);
		if (cmd == BR_NOOP || cmd == BR_TRANSACTION_COMPLETE || cmd == BR_SPAWN_LOOPER)
			continue;
		if (cmd == BR_FAILED_REPLY || cmd == BR_DEAD_REPLY || cmd == BR_FROZEN_REPLY) {
			*out_br = cmd;
			struct binder_extended_error ee;
			memset(&ee, 0, sizeof(ee));
			if (ioctl(fd, BINDER_GET_EXTENDED_ERROR, &ee) == 0)
				*out_param = ee.param;
			return 0;
		}
		if (cmd == BR_REPLY) {
			struct binder_transaction_data rtr;
			memcpy(&rtr, rbuf + off, sizeof(rtr));
			off += sizeof(rtr);
			b_free_buffer(fd, rtr.data.ptr.buffer);
			*out_br = BR_REPLY;
			return 0;
		}
	}
	return -1;
}

int main(int argc, char **argv)
{
	if (argc >= 2 && strcmp(argv[1], "--server") == 0)
		return server_run();

	printf("TEST binder_errors: ENOSPC, EINVAL, EFAULT, EPERM, EBUSY, truncated cmds, bad offsets/objects\n");
	fflush(stdout);
	B_CHECK(b_mount_binderfs() == 0, "mount binderfs");
	unlink(ERR_READY);

	pid_t srv = b_spawn(argv[0], "--server", NULL, NULL);
	B_CHECK(srv > 0 && b_wait_file(ERR_READY, 5000) == 0, "error test server started");

	struct b_lat lat;
	b_lat_init(&lat, 64);

	/* 1. mmap error paths */
	{
		int fd = open(B_DEV, O_RDWR | O_CLOEXEC);
		B_CHECK(fd >= 0, "open %s for mmap error checks", B_DEV);

		void *p = mmap(NULL, 64 * 1024, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0);
		B_CHECK(p == MAP_FAILED && errno == EPERM, "mmap PROT_WRITE MAP_PRIVATE -> EPERM");

		p = mmap(NULL, 64 * 1024, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
		B_CHECK(p == MAP_FAILED && errno == EPERM, "mmap PROT_WRITE MAP_SHARED -> EPERM");

		p = mmap(NULL, 64 * 1024, PROT_READ, MAP_PRIVATE, fd, 4096);
		B_CHECK(p == MAP_FAILED && errno == EINVAL, "mmap nonzero offset -> EINVAL");

		p = mmap(NULL, 0, PROT_READ, MAP_PRIVATE, fd, 0);
		B_CHECK(p == MAP_FAILED && errno == EINVAL, "mmap len=0 -> EINVAL");

		void *vm = mmap(NULL, 64 * 1024, PROT_READ, MAP_PRIVATE | MAP_NORESERVE, fd, 0);
		B_CHECK(vm != MAP_FAILED, "valid mmap 64 KiB");

		p = mmap(NULL, 64 * 1024, PROT_READ, MAP_PRIVATE | MAP_NORESERVE, fd, 0);
		B_CHECK(p == MAP_FAILED && errno == EBUSY, "second mmap on same fd -> EBUSY");

		munmap(vm, 64 * 1024);
		close(fd);
	}

	struct b_ctx c;
	B_CHECK(b_open(&c, B_DEV, 64 * 1024) == 0, "client open+mmap");
	B_CHECK(b_enter_looper(c.fd) == 0, "client enter looper");

	/* 2. Foreign / invalid user pointers -> EFAULT */
	{
		int ctl = open(B_CTL, O_RDWR | O_CLOEXEC);
		B_CHECK(ctl >= 0, "open binder-control");
		B_CHECK(ioctl(ctl, BINDER_CTL_ADD, NULL) < 0 && errno == EFAULT,
			"BINDER_CTL_ADD(NULL) -> EFAULT");
		close(ctl);

		B_CHECK(ioctl(c.fd, BINDER_WRITE_READ, NULL) < 0 && errno == EFAULT,
			"BINDER_WRITE_READ(NULL) -> EFAULT");
		B_CHECK(ioctl(c.fd, BINDER_WRITE_READ, (void *)0x100) < 0 && errno == EFAULT,
			"BINDER_WRITE_READ(0x100) -> EFAULT");
		B_CHECK(ioctl(c.fd, BINDER_WRITE_READ, (void *)(uintptr_t)0xdeadbeef00000000ULL) < 0 && errno == EFAULT,
			"BINDER_WRITE_READ(non-canonical) -> EFAULT");
		B_CHECK(ioctl(c.fd, BINDER_VERSION, NULL) < 0 && errno == EFAULT,
			"BINDER_VERSION(NULL) -> EFAULT");
		B_CHECK(ioctl(c.fd, BINDER_SET_MAX_THREADS, (void *)0x1000) < 0 && errno == EFAULT,
			"BINDER_SET_MAX_THREADS(0x1000) -> EFAULT");
		B_CHECK(ioctl(c.fd, BINDER_GET_EXTENDED_ERROR, NULL) < 0 && errno == EFAULT,
			"BINDER_GET_EXTENDED_ERROR(NULL) -> EFAULT");

		struct binder_write_read bwr;
		memset(&bwr, 0, sizeof(bwr));
		bwr.write_buffer = 0x100;
		bwr.write_size = 4;
		B_CHECK(ioctl(c.fd, BINDER_WRITE_READ, &bwr) < 0 && errno == EFAULT,
			"bwr.write_buffer=0x100 -> EFAULT");

		memset(&bwr, 0, sizeof(bwr));
		bwr.read_buffer = 0xdeadbeef00000000ULL;
		bwr.read_size = 32;
		B_CHECK(ioctl(c.fd, BINDER_WRITE_READ, &bwr) < 0 && errno == EFAULT,
			"bwr.read_buffer=non-canonical -> EFAULT");
	}

	/* 3. Truncated commands, bad sizes, unknown ioctl -> EINVAL */
	{
		B_CHECK(ioctl(c.fd, _IO('b', 99), 0) < 0 && errno == EINVAL,
			"unknown binder ioctl -> EINVAL");

		uint8_t dummy[16] = { 0 };
		struct binder_write_read bwr;

		memset(&bwr, 0, sizeof(bwr));
		bwr.write_buffer = (binder_uintptr_t)(uintptr_t)dummy;
		bwr.write_size = 4;
		bwr.write_consumed = 8;
		B_CHECK(ioctl(c.fd, BINDER_WRITE_READ, &bwr) < 0 && errno == EINVAL,
			"write_consumed > write_size -> EINVAL");

		memset(&bwr, 0, sizeof(bwr));
		bwr.read_buffer = (binder_uintptr_t)(uintptr_t)dummy;
		bwr.read_size = 2;
		B_CHECK(ioctl(c.fd, BINDER_WRITE_READ, &bwr) < 0 && errno == EINVAL,
			"read_size=2 (<4) -> EINVAL");

		/* Truncated command header (2 bytes) */
		memset(&bwr, 0, sizeof(bwr));
		bwr.write_buffer = (binder_uintptr_t)(uintptr_t)dummy;
		bwr.write_size = 2;
		B_CHECK(ioctl(c.fd, BINDER_WRITE_READ, &bwr) < 0 && errno == EINVAL,
			"truncated cmd header (2 B) -> EINVAL");

		/* Truncated BC_TRANSACTION (only 4 + 8 bytes instead of 4 + 64) */
		uint32_t trunc_tx[3] = { BC_TRANSACTION, 0, 0 };
		memset(&bwr, 0, sizeof(bwr));
		bwr.write_buffer = (binder_uintptr_t)(uintptr_t)trunc_tx;
		bwr.write_size = sizeof(trunc_tx);
		B_CHECK(ioctl(c.fd, BINDER_WRITE_READ, &bwr) < 0 && errno == EINVAL,
			"truncated BC_TRANSACTION -> EINVAL");

		/* Truncated BC_FREE_BUFFER (only 4 + 2 bytes) */
		uint8_t trunc_fb[6];
		uint32_t fb_cmd = BC_FREE_BUFFER;
		memcpy(trunc_fb, &fb_cmd, 4);
		memset(&bwr, 0, sizeof(bwr));
		bwr.write_buffer = (binder_uintptr_t)(uintptr_t)trunc_fb;
		bwr.write_size = sizeof(trunc_fb);
		B_CHECK(ioctl(c.fd, BINDER_WRITE_READ, &bwr) < 0 && errno == EINVAL,
			"truncated BC_FREE_BUFFER -> EINVAL");

		/* Unknown BC command */
		uint32_t bad_cmd = 0xdeadbeefU;
		memset(&bwr, 0, sizeof(bwr));
		bwr.write_buffer = (binder_uintptr_t)(uintptr_t)&bad_cmd;
		bwr.write_size = sizeof(bad_cmd);
		B_CHECK(ioctl(c.fd, BINDER_WRITE_READ, &bwr) < 0 && errno == EINVAL,
			"unknown BC command -> EINVAL");
	}

	/* 4. Transaction-level errors: ENOSPC, bad pointers, bad offsets, bad object sizes */
	uint32_t br = 0;
	int32_t param = 0;

	/* 4a. Buffer full (sync 128 KiB to 64 KiB server) -> BR_FAILED_REPLY + -ENOSPC */
	{
		uint8_t *big = (uint8_t *)calloc(1, 128 * 1024);
		struct binder_transaction_data tr;
		memset(&tr, 0, sizeof(tr));
		tr.target.handle = 0;
		tr.code = CODE_ECHO;
		tr.data_size = 128 * 1024;
		tr.data.ptr.buffer = (binder_uintptr_t)(uintptr_t)big;
		uint64_t t0 = b_now_ns();
		B_CHECK(send_and_get_error(c.fd, BC_TRANSACTION, &tr, sizeof(tr), &br, &param) == 0 &&
			br == BR_FAILED_REPLY && param == -ENOSPC,
			"sync buffer full -> BR_FAILED_REPLY (br=0x%x param=%d)", br, param);
		b_lat_add(&lat, b_now_ns() - t0);
		free(big);
	}

	/* 4b. Buffer full (async 40 KiB to 64 KiB server -> 32 KiB async cap) -> -ENOSPC */
	{
		uint8_t *big = (uint8_t *)calloc(1, 40 * 1024);
		struct binder_transaction_data tr;
		memset(&tr, 0, sizeof(tr));
		tr.target.handle = 0;
		tr.code = CODE_ECHO;
		tr.flags = TF_ONE_WAY;
		tr.data_size = 40 * 1024;
		tr.data.ptr.buffer = (binder_uintptr_t)(uintptr_t)big;
		uint64_t t0 = b_now_ns();
		B_CHECK(send_and_get_error(c.fd, BC_TRANSACTION, &tr, sizeof(tr), &br, &param) == 0 &&
			br == BR_FAILED_REPLY && param == -ENOSPC,
			"async buffer full -> BR_FAILED_REPLY (br=0x%x param=%d)", br, param);
		b_lat_add(&lat, b_now_ns() - t0);
		free(big);
	}

	/* 4c. Bad data pointer inside BC_TRANSACTION -> BR_FAILED_REPLY + -EFAULT */
	{
		struct binder_transaction_data tr;
		memset(&tr, 0, sizeof(tr));
		tr.target.handle = 0;
		tr.code = CODE_ECHO;
		tr.data_size = 32;
		tr.data.ptr.buffer = 0x100;
		uint64_t t0 = b_now_ns();
		B_CHECK(send_and_get_error(c.fd, BC_TRANSACTION, &tr, sizeof(tr), &br, &param) == 0 &&
			br == BR_FAILED_REPLY && param == -EFAULT,
			"bad data.ptr.buffer -> BR_FAILED_REPLY -EFAULT (br=0x%x param=%d)", br, param);
		b_lat_add(&lat, b_now_ns() - t0);
	}

	/* 4d. Bad offsets pointer -> BR_FAILED_REPLY + -EFAULT */
	{
		uint8_t data[32] = { 0 };
		struct binder_transaction_data tr;
		memset(&tr, 0, sizeof(tr));
		tr.target.handle = 0;
		tr.code = CODE_ECHO;
		tr.data_size = sizeof(data);
		tr.offsets_size = sizeof(binder_size_t);
		tr.data.ptr.buffer = (binder_uintptr_t)(uintptr_t)data;
		tr.data.ptr.offsets = 0x200;
		uint64_t t0 = b_now_ns();
		B_CHECK(send_and_get_error(c.fd, BC_TRANSACTION, &tr, sizeof(tr), &br, &param) == 0 &&
			br == BR_FAILED_REPLY && param == -EFAULT,
			"bad data.ptr.offsets -> BR_FAILED_REPLY -EFAULT (br=0x%x param=%d)", br, param);
		b_lat_add(&lat, b_now_ns() - t0);
	}

	/* 4e. Unaligned offsets_size -> BR_FAILED_REPLY + -EINVAL */
	{
		uint8_t data[32] = { 0 };
		uint32_t bad_off = 0;
		struct binder_transaction_data tr;
		memset(&tr, 0, sizeof(tr));
		tr.target.handle = 0;
		tr.code = CODE_ECHO;
		tr.data_size = sizeof(data);
		tr.offsets_size = 4; /* not multiple of sizeof(binder_size_t)=8 */
		tr.data.ptr.buffer = (binder_uintptr_t)(uintptr_t)data;
		tr.data.ptr.offsets = (binder_uintptr_t)(uintptr_t)&bad_off;
		uint64_t t0 = b_now_ns();
		B_CHECK(send_and_get_error(c.fd, BC_TRANSACTION, &tr, sizeof(tr), &br, &param) == 0 &&
			br == BR_FAILED_REPLY && param == -EINVAL,
			"unaligned offsets_size -> BR_FAILED_REPLY -EINVAL (br=0x%x param=%d)", br, param);
		b_lat_add(&lat, b_now_ns() - t0);
	}

	/* 4f. Out-of-bounds offset in offsets array -> BR_FAILED_REPLY */
	{
		uint8_t data[32] = { 0 };
		binder_size_t oob = 4096;
		struct binder_transaction_data tr;
		memset(&tr, 0, sizeof(tr));
		tr.target.handle = 0;
		tr.code = CODE_ECHO;
		tr.data_size = sizeof(data);
		tr.offsets_size = sizeof(oob);
		tr.data.ptr.buffer = (binder_uintptr_t)(uintptr_t)data;
		tr.data.ptr.offsets = (binder_uintptr_t)(uintptr_t)&oob;
		uint64_t t0 = b_now_ns();
		B_CHECK(send_and_get_error(c.fd, BC_TRANSACTION, &tr, sizeof(tr), &br, &param) == 0 &&
			br == BR_FAILED_REPLY && (param == -EINVAL || param == -EFAULT),
			"out-of-bounds object offset -> BR_FAILED_REPLY (br=0x%x param=%d)", br, param);
		b_lat_add(&lat, b_now_ns() - t0);
	}

	/* 4g. Out-of-order / overlapping offsets -> BR_FAILED_REPLY + -EINVAL */
	{
		struct flat_binder_object objs[2];
		memset(objs, 0, sizeof(objs));
		objs[0].hdr.type = BINDER_TYPE_BINDER;
		objs[1].hdr.type = BINDER_TYPE_BINDER;
		binder_size_t offs[2] = { sizeof(objs[0]), 0 };
		struct binder_transaction_data tr;
		memset(&tr, 0, sizeof(tr));
		tr.target.handle = 0;
		tr.code = CODE_ECHO;
		tr.data_size = sizeof(objs);
		tr.offsets_size = sizeof(offs);
		tr.data.ptr.buffer = (binder_uintptr_t)(uintptr_t)objs;
		tr.data.ptr.offsets = (binder_uintptr_t)(uintptr_t)offs;
		uint64_t t0 = b_now_ns();
		B_CHECK(send_and_get_error(c.fd, BC_TRANSACTION, &tr, sizeof(tr), &br, &param) == 0 &&
			br == BR_FAILED_REPLY && (param == -EINVAL || param == -EFAULT),
			"out-of-order offsets -> BR_FAILED_REPLY (br=0x%x param=%d)", br, param);
		b_lat_add(&lat, b_now_ns() - t0);
	}

	/* 4h. Truncated object (data_size smaller than flat_binder_object) -> BR_FAILED_REPLY -EINVAL */
	{
		uint32_t trunc_obj[3] = { BINDER_TYPE_BINDER, 0, 0 };
		binder_size_t off0 = 0;
		struct binder_transaction_data tr;
		memset(&tr, 0, sizeof(tr));
		tr.target.handle = 0;
		tr.code = CODE_ECHO;
		tr.data_size = sizeof(trunc_obj);
		tr.offsets_size = sizeof(off0);
		tr.data.ptr.buffer = (binder_uintptr_t)(uintptr_t)trunc_obj;
		tr.data.ptr.offsets = (binder_uintptr_t)(uintptr_t)&off0;
		uint64_t t0 = b_now_ns();
		B_CHECK(send_and_get_error(c.fd, BC_TRANSACTION, &tr, sizeof(tr), &br, &param) == 0 &&
			br == BR_FAILED_REPLY && param == -EINVAL,
			"truncated binder object -> BR_FAILED_REPLY -EINVAL (br=0x%x param=%d)", br, param);
		b_lat_add(&lat, b_now_ns() - t0);
	}

	/* 4i. Unknown object type -> BR_FAILED_REPLY -EINVAL */
	{
		struct flat_binder_object bad_obj;
		memset(&bad_obj, 0, sizeof(bad_obj));
		bad_obj.hdr.type = 0x12345678U;
		binder_size_t off0 = 0;
		struct binder_transaction_data tr;
		memset(&tr, 0, sizeof(tr));
		tr.target.handle = 0;
		tr.code = CODE_ECHO;
		tr.data_size = sizeof(bad_obj);
		tr.offsets_size = sizeof(off0);
		tr.data.ptr.buffer = (binder_uintptr_t)(uintptr_t)&bad_obj;
		tr.data.ptr.offsets = (binder_uintptr_t)(uintptr_t)&off0;
		uint64_t t0 = b_now_ns();
		B_CHECK(send_and_get_error(c.fd, BC_TRANSACTION, &tr, sizeof(tr), &br, &param) == 0 &&
			br == BR_FAILED_REPLY && param == -EINVAL,
			"invalid object type -> BR_FAILED_REPLY -EINVAL (br=0x%x param=%d)", br, param);
		b_lat_add(&lat, b_now_ns() - t0);
	}

	/* 4j. Unaligned BC_TRANSACTION_SG buffers_size -> BR_FAILED_REPLY -EINVAL */
	{
		struct binder_transaction_data_sg tr_sg;
		memset(&tr_sg, 0, sizeof(tr_sg));
		tr_sg.transaction_data.target.handle = 0;
		tr_sg.transaction_data.code = CODE_ECHO;
		tr_sg.buffers_size = 3; /* not 8-byte aligned */
		uint64_t t0 = b_now_ns();
		B_CHECK(send_and_get_error(c.fd, BC_TRANSACTION_SG, &tr_sg, sizeof(tr_sg), &br, &param) == 0 &&
			br == BR_FAILED_REPLY && param == -EINVAL,
			"unaligned SG buffers_size -> BR_FAILED_REPLY -EINVAL (br=0x%x param=%d)", br, param);
		b_lat_add(&lat, b_now_ns() - t0);
	}

	/* 4k. BINDER_TYPE_PTR with invalid user buffer pointer -> BR_FAILED_REPLY */
	{
		struct binder_buffer_object bbo;
		memset(&bbo, 0, sizeof(bbo));
		bbo.hdr.type = BINDER_TYPE_PTR;
		bbo.buffer = 0x100;
		bbo.length = 16;
		binder_size_t off0 = 0;
		struct binder_transaction_data_sg tr_sg;
		memset(&tr_sg, 0, sizeof(tr_sg));
		tr_sg.transaction_data.target.handle = 0;
		tr_sg.transaction_data.code = CODE_ECHO;
		tr_sg.transaction_data.data_size = sizeof(bbo);
		tr_sg.transaction_data.offsets_size = sizeof(off0);
		tr_sg.transaction_data.data.ptr.buffer = (binder_uintptr_t)(uintptr_t)&bbo;
		tr_sg.transaction_data.data.ptr.offsets = (binder_uintptr_t)(uintptr_t)&off0;
		tr_sg.buffers_size = 16;
		uint64_t t0 = b_now_ns();
		B_CHECK(send_and_get_error(c.fd, BC_TRANSACTION_SG, &tr_sg, sizeof(tr_sg), &br, &param) == 0 &&
			br == BR_FAILED_REPLY,
			"BINDER_TYPE_PTR bad user ptr -> BR_FAILED_REPLY (br=0x%x param=%d)", br, param);
		b_lat_add(&lat, b_now_ns() - t0);
	}

	/* 5. Server must still be healthy after all malformed calls! */
	{
		struct binder_transaction_data tr;
		memset(&tr, 0, sizeof(tr));
		tr.target.handle = 0;
		tr.code = CODE_ECHO;
		B_CHECK(send_and_get_error(c.fd, BC_TRANSACTION, &tr, sizeof(tr), &br, &param) == 0 &&
			br == BR_REPLY,
			"server still healthy after error barrage");

		tr.code = CODE_STOP;
		send_and_get_error(c.fd, BC_TRANSACTION, &tr, sizeof(tr), &br, &param);
	}

	b_close(&c);
	B_CHECK(b_wait_ok(srv) == 0, "error test server exited cleanly");
	b_lat_print("error_path_calls", &lat);
	b_lat_free(&lat);
	B_REPORT("binder_errors");
	return b_fails ? 1 : 0;
}
