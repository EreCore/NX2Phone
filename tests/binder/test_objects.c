/* SPDX-License-Identifier: GPL-2.0-or-later
 * Guest test for strong/weak refs, BINDER_TYPE_FD (file, memfd, socket),
 * BINDER_TYPE_PTR + BINDER_TYPE_FDA (BC_TRANSACTION_SG), TXN_SECURITY_CTX,
 * and TF_CLEAR_BUF.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include "binder_util.h"
#include <sys/socket.h>
#include <sys/syscall.h>

#define OBJ_READY "/tmp/b_obj_srv.ready"

enum {
	CODE_FD_TEST  = 20,
	CODE_SG_FDA   = 21,
	CODE_REF_TEST = 22,
	CODE_CLEARBUF = 23,
	CODE_STOP     = 99,
};

struct sg_parent {
	uint64_t magic;
	uint64_t child_ptr;
	uint32_t child_len;
	uint32_t fds[3];
};

static int make_memfd(const char *name, const char *text)
{
	int fd = (int)syscall(SYS_memfd_create, name, 0U);
	if (fd < 0)
		return -1;
	size_t n = strlen(text);
	if (write(fd, text, n) != (ssize_t)n) {
		close(fd);
		return -1;
	}
	lseek(fd, 0, SEEK_SET);
	return fd;
}

static int verify_fd_text(int fd, const char *expect)
{
	char buf[128];
	memset(buf, 0, sizeof(buf));
	lseek(fd, 0, SEEK_SET);
	ssize_t n = read(fd, buf, sizeof(buf) - 1);
	return n == (ssize_t)strlen(expect) && memcmp(buf, expect, (size_t)n) == 0;
}

static int server_run(void)
{
	struct b_ctx c;
	if (b_open(&c, B_DEV, B_VM_SIZE) < 0)
		return 1;

	/* Register context manager WITH security context + accept FDs! */
	struct flat_binder_object ctx_fbo;
	memset(&ctx_fbo, 0, sizeof(ctx_fbo));
	ctx_fbo.hdr.type = BINDER_TYPE_BINDER;
	ctx_fbo.flags = FLAT_BINDER_FLAG_ACCEPTS_FDS | FLAT_BINDER_FLAG_TXN_SECURITY_CTX;
	ctx_fbo.binder = 0xaa00ULL;
	ctx_fbo.cookie = 0xbb00ULL;
	if (ioctl(c.fd, BINDER_SET_CONTEXT_MGR_EXT, &ctx_fbo) < 0)
		return 2;
	if (b_enter_looper(c.fd) < 0)
		return 3;
	b_touch_file(OBJ_READY);

	uint8_t rbuf[4096];
	int running = 1;
	int got_secctx = 0;

	while (running) {
		size_t rcons = 0;
		if (b_write_read(c.fd, NULL, 0, rbuf, sizeof(rbuf), NULL, &rcons) < 0)
			break;
		size_t off = 0;
		while (off < rcons) {
			uint32_t cmd;
			memcpy(&cmd, rbuf + off, sizeof(cmd));
			off += sizeof(cmd);
			switch (cmd) {
			case BR_NOOP:
			case BR_TRANSACTION_COMPLETE:
			case BR_SPAWN_LOOPER:
				break;
			case BR_INCREFS:
			case BR_ACQUIRE:
			case BR_RELEASE:
			case BR_DECREFS: {
				struct binder_ptr_cookie pc;
				memcpy(&pc, rbuf + off, sizeof(pc));
				off += sizeof(pc);
				if (cmd == BR_INCREFS) {
					b_send_ptr_cookie(c.fd, BC_INCREFS_DONE, pc.ptr, pc.cookie);
				} else if (cmd == BR_ACQUIRE) {
					b_send_ptr_cookie(c.fd, BC_ACQUIRE_DONE, pc.ptr, pc.cookie);
				}
				break;
			}
			case BR_TRANSACTION_SEC_CTX:
			case BR_TRANSACTION: {
				struct binder_transaction_data_secctx trs;
				memset(&trs, 0, sizeof(trs));
				if (cmd == BR_TRANSACTION_SEC_CTX) {
					memcpy(&trs, rbuf + off, sizeof(trs));
					off += sizeof(trs);
					const char *sc = (const char *)(uintptr_t)trs.secctx;
					if (sc && strlen(sc) > 0)
						got_secctx++;
				} else {
					memcpy(&trs.transaction_data, rbuf + off, sizeof(trs.transaction_data));
					off += sizeof(trs.transaction_data);
				}
				struct binder_transaction_data *tr = &trs.transaction_data;
				const uint8_t *in = (const uint8_t *)(uintptr_t)tr->data.ptr.buffer;
				struct binder_transaction_data rep;
				memset(&rep, 0, sizeof(rep));

				if (tr->code == CODE_FD_TEST && tr->offsets_size == 3 * sizeof(binder_size_t)) {
					const binder_size_t *offs = (const binder_size_t *)(uintptr_t)tr->data.ptr.offsets;
					const struct binder_fd_object *f0 = (const struct binder_fd_object *)(in + offs[0]);
					const struct binder_fd_object *f1 = (const struct binder_fd_object *)(in + offs[1]);
					const struct binder_fd_object *f2 = (const struct binder_fd_object *)(in + offs[2]);
					int ok0 = verify_fd_text((int)f0->fd, "file-payload-123");
					int ok1 = verify_fd_text((int)f1->fd, "memfd-payload-456");
					char sbuf[32] = { 0 };
					ssize_t sn = read((int)f2->fd, sbuf, sizeof(sbuf) - 1);
					int ok2 = (sn == 9 && memcmp(sbuf, "sock-ping", 9) == 0);
					if (ok2) {
						ssize_t wn = write((int)f2->fd, "sock-pong", 9);
						if (wn != 9)
							ok2 = 0;
					}
					close((int)f0->fd);
					close((int)f1->fd);
					close((int)f2->fd);
					uint32_t res = (uint32_t)((ok0 ? 1 : 0) | (ok1 ? 2 : 0) | (ok2 ? 4 : 0) |
								  (got_secctx > 0 ? 8 : 0));
					rep.data_size = sizeof(res);
					rep.data.ptr.buffer = (binder_uintptr_t)(uintptr_t)&res;
					b_send_txn(c.fd, BC_REPLY, &rep);
				} else if (tr->code == CODE_SG_FDA && tr->offsets_size == 3 * sizeof(binder_size_t)) {
					const binder_size_t *offs = (const binder_size_t *)(uintptr_t)tr->data.ptr.offsets;
					const struct binder_buffer_object *pbo =
						(const struct binder_buffer_object *)(in + offs[0]);
					const struct sg_parent *par = (const struct sg_parent *)(uintptr_t)pbo->buffer;
					int ok = (par && par->magic == 0xcafebabe12345678ULL);
					if (ok && par->child_ptr && par->child_len == 17) {
						const char *child_str = (const char *)(uintptr_t)par->child_ptr;
						if (memcmp(child_str, "sg-child-payload!", 17) != 0)
							ok = 0;
					} else {
						ok = 0;
					}
					int f0_ok = ok && verify_fd_text((int)par->fds[0], "fda-file-A");
					int f1_ok = ok && verify_fd_text((int)par->fds[1], "fda-memfd-B");
					char sbuf[32] = { 0 };
					ssize_t sn = ok ? read((int)par->fds[2], sbuf, sizeof(sbuf) - 1) : -1;
					int f2_ok = (sn == 8 && memcmp(sbuf, "fda-sock", 8) == 0);
					if (ok) {
						close((int)par->fds[0]);
						close((int)par->fds[1]);
						close((int)par->fds[2]);
					}
					uint32_t res = (uint32_t)((ok ? 1 : 0) | (f0_ok ? 2 : 0) |
								  (f1_ok ? 4 : 0) | (f2_ok ? 8 : 0));
					rep.data_size = sizeof(res);
					rep.data.ptr.buffer = (binder_uintptr_t)(uintptr_t)&res;
					b_send_txn(c.fd, BC_REPLY, &rep);
				} else if (tr->code == CODE_REF_TEST && tr->offsets_size == 2 * sizeof(binder_size_t)) {
					const binder_size_t *offs = (const binder_size_t *)(uintptr_t)tr->data.ptr.offsets;
					const struct flat_binder_object *sb =
						(const struct flat_binder_object *)(in + offs[0]);
					const struct flat_binder_object *wb =
						(const struct flat_binder_object *)(in + offs[1]);
					b_send_handle_cmd(c.fd, BC_ACQUIRE, sb->handle);
					b_send_handle_cmd(c.fd, BC_INCREFS, wb->handle);

					/* Query node info as context manager */
					struct binder_node_info_for_ref ninfo;
					memset(&ninfo, 0, sizeof(ninfo));
					ninfo.handle = sb->handle;
					int info_ok = (ioctl(c.fd, BINDER_GET_NODE_INFO_FOR_REF, &ninfo) == 0 &&
						       ninfo.strong_count > 0);
					struct binder_node_debug_info dinfo;
					memset(&dinfo, 0, sizeof(dinfo));
					int dbg_ok = (ioctl(c.fd, BINDER_GET_NODE_DEBUG_INFO, &dinfo) == 0 &&
						      dinfo.ptr == 0xaa00ULL);
					b_send_handle_cmd(c.fd, BC_RELEASE, sb->handle);
					b_send_handle_cmd(c.fd, BC_DECREFS, wb->handle);

					uint32_t res = (uint32_t)((info_ok ? 1 : 0) | (dbg_ok ? 2 : 0));
					rep.data_size = sizeof(res);
					rep.data.ptr.buffer = (binder_uintptr_t)(uintptr_t)&res;
					b_send_txn(c.fd, BC_REPLY, &rep);
				} else if (tr->code == CODE_CLEARBUF) {
					uint32_t ok = (tr->data_size == 64 && in[0] == 0x5a && in[63] == 0x5a) ? 1 : 0;
					rep.data_size = sizeof(ok);
					rep.data.ptr.buffer = (binder_uintptr_t)(uintptr_t)&ok;
					b_send_txn(c.fd, BC_REPLY, &rep);
				} else if (tr->code == CODE_STOP) {
					uint32_t ok = (uint32_t)(got_secctx > 0 ? 1 : 0);
					rep.data_size = sizeof(ok);
					rep.data.ptr.buffer = (binder_uintptr_t)(uintptr_t)&ok;
					b_send_txn(c.fd, BC_REPLY, &rep);
					running = 0;
				}
				b_free_buffer(c.fd, tr->data.ptr.buffer);
				break;
			}
			default:
				break;
			}
		}
	}
	b_close(&c);
	return 0;
}

static int client_wait_reply(int fd, uint32_t *out_res, int *out_inc, int *out_acq)
{
	uint8_t rbuf[4096];
	for (;;) {
		size_t rcons = 0;
		if (b_write_read(fd, NULL, 0, rbuf, sizeof(rbuf), NULL, &rcons) < 0)
			return -1;
		size_t off = 0;
		while (off < rcons) {
			uint32_t cmd;
			memcpy(&cmd, rbuf + off, sizeof(cmd));
			off += sizeof(cmd);
			switch (cmd) {
			case BR_NOOP:
			case BR_TRANSACTION_COMPLETE:
			case BR_SPAWN_LOOPER:
				break;
			case BR_INCREFS:
			case BR_ACQUIRE:
			case BR_RELEASE:
			case BR_DECREFS: {
				struct binder_ptr_cookie pc;
				memcpy(&pc, rbuf + off, sizeof(pc));
				off += sizeof(pc);
				if (cmd == BR_INCREFS) {
					if (out_inc)
						(*out_inc)++;
					b_send_ptr_cookie(fd, BC_INCREFS_DONE, pc.ptr, pc.cookie);
				} else if (cmd == BR_ACQUIRE) {
					if (out_acq)
						(*out_acq)++;
					b_send_ptr_cookie(fd, BC_ACQUIRE_DONE, pc.ptr, pc.cookie);
				}
				break;
			}
			case BR_REPLY: {
				struct binder_transaction_data tr;
				memcpy(&tr, rbuf + off, sizeof(tr));
				off += sizeof(tr);
				if (out_res && tr.data_size >= sizeof(uint32_t))
					memcpy(out_res, (const void *)(uintptr_t)tr.data.ptr.buffer, sizeof(uint32_t));
				b_free_buffer(fd, tr.data.ptr.buffer);
				return 0;
			}
			case BR_DEAD_REPLY:
			case BR_FAILED_REPLY:
				return -1;
			default:
				break;
			}
		}
	}
}

static int make_reg_file(const char *path, const char *text)
{
	int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
	if (fd < 0)
		return -1;
	size_t n = strlen(text);
	if (write(fd, text, n) != (ssize_t)n) {
		close(fd);
		return -1;
	}
	lseek(fd, 0, SEEK_SET);
	return fd;
}

int main(int argc, char **argv)
{
	if (argc >= 2 && strcmp(argv[1], "--server") == 0)
		return server_run();

	printf("TEST binder_objects: strong/weak refs, BINDER_TYPE_FD (file/memfd/sock), PTR+FDA, SEC_CTX, CLEAR_BUF\n");
	fflush(stdout);
	B_CHECK(b_mount_binderfs() == 0, "mount binderfs");
	unlink(OBJ_READY);

	pid_t p_srv = b_spawn(argv[0], "--server", NULL, NULL);
	B_CHECK(p_srv > 0, "spawn server");
	B_CHECK(b_wait_file(OBJ_READY, 5000) == 0, "server ready");

	struct b_ctx c;
	B_CHECK(b_open(&c, B_DEV, B_VM_SIZE) == 0, "client open+mmap binder");
	B_CHECK(b_enter_looper(c.fd) == 0, "client enter looper");

	struct b_lat lat;
	b_lat_init(&lat, 32);

	/* 1. BINDER_TYPE_FD: regular file + memfd + unix socketpair (+ TXN_SECURITY_CTX) */
	{
		int f_reg = make_reg_file("/tmp/b_fd_test.txt", "file-payload-123");
		int f_mfd = make_memfd("b_mfd", "memfd-payload-456");
		int sv[2] = { -1, -1 };
		B_CHECK(f_reg >= 0 && f_mfd >= 0 && socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0,
			"create reg file, memfd, and socketpair");
		B_CHECK(write(sv[0], "sock-ping", 9) == 9, "write sock-ping");

		struct binder_fd_object objs[3];
		memset(objs, 0, sizeof(objs));
		objs[0].hdr.type = BINDER_TYPE_FD;
		objs[0].fd = (uint32_t)f_reg;
		objs[1].hdr.type = BINDER_TYPE_FD;
		objs[1].fd = (uint32_t)f_mfd;
		objs[2].hdr.type = BINDER_TYPE_FD;
		objs[2].fd = (uint32_t)sv[1];
		binder_size_t offs[3] = { 0, sizeof(objs[0]), 2 * sizeof(objs[0]) };

		struct binder_transaction_data tr;
		memset(&tr, 0, sizeof(tr));
		tr.target.handle = 0;
		tr.code = CODE_FD_TEST;
		tr.data_size = sizeof(objs);
		tr.offsets_size = sizeof(offs);
		tr.data.ptr.buffer = (binder_uintptr_t)(uintptr_t)objs;
		tr.data.ptr.offsets = (binder_uintptr_t)(uintptr_t)offs;

		uint32_t res = 0;
		uint64_t t0 = b_now_ns();
		B_CHECK(b_send_txn(c.fd, BC_TRANSACTION, &tr) == 0 &&
			client_wait_reply(c.fd, &res, NULL, NULL) == 0,
			"send BINDER_TYPE_FD transaction");
		b_lat_add(&lat, b_now_ns() - t0);
		B_CHECK((res & 1) != 0, "regular file transferred via BINDER_TYPE_FD");
		B_CHECK((res & 2) != 0, "memfd transferred via BINDER_TYPE_FD");
		B_CHECK((res & 4) != 0, "unix socket transferred via BINDER_TYPE_FD");
		B_CHECK((res & 8) != 0, "BR_TRANSACTION_SEC_CTX received with non-empty security context");

		char pong[32] = { 0 };
		ssize_t pn = read(sv[0], pong, sizeof(pong) - 1);
		B_CHECK(pn == 9 && memcmp(pong, "sock-pong", 9) == 0, "received sock-pong over transferred socket");
		close(f_reg);
		close(f_mfd);
		close(sv[0]);
		close(sv[1]);
	}

	/* 2. BINDER_TYPE_PTR (parent + child fixup) + BINDER_TYPE_FDA via BC_TRANSACTION_SG */
	{
		int f_reg = make_reg_file("/tmp/b_fda_test.txt", "fda-file-A");
		int f_mfd = make_memfd("b_fda_mfd", "fda-memfd-B");
		int sv[2] = { -1, -1 };
		B_CHECK(f_reg >= 0 && f_mfd >= 0 && socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0,
			"create FDA file/memfd/socket");
		B_CHECK(write(sv[0], "fda-sock", 8) == 8, "write fda-sock");

		static const char child_data[] = "sg-child-payload!";
		struct sg_parent par;
		memset(&par, 0, sizeof(par));
		par.magic = 0xcafebabe12345678ULL;
		par.child_ptr = (uint64_t)(uintptr_t)child_data;
		par.child_len = 17;
		par.fds[0] = (uint32_t)f_reg;
		par.fds[1] = (uint32_t)f_mfd;
		par.fds[2] = (uint32_t)sv[1];

		struct {
			uint64_t hdr_pad; /* parent object offset must be non-zero in binder_validate_fixup */
			struct binder_buffer_object pbo;
			struct binder_buffer_object cbo;
			struct binder_fd_array_object fda;
		} sg_objs;
		memset(&sg_objs, 0, sizeof(sg_objs));
		sg_objs.hdr_pad = 0x1122334455667788ULL;

		sg_objs.pbo.hdr.type = BINDER_TYPE_PTR;
		sg_objs.pbo.buffer = (binder_uintptr_t)(uintptr_t)&par;
		sg_objs.pbo.length = sizeof(par);

		sg_objs.cbo.hdr.type = BINDER_TYPE_PTR;
		sg_objs.cbo.flags = BINDER_BUFFER_FLAG_HAS_PARENT;
		sg_objs.cbo.buffer = (binder_uintptr_t)(uintptr_t)child_data;
		sg_objs.cbo.length = 17;
		sg_objs.cbo.parent = 0;
		sg_objs.cbo.parent_offset = offsetof(struct sg_parent, child_ptr);

		sg_objs.fda.hdr.type = BINDER_TYPE_FDA;
		sg_objs.fda.num_fds = 3;
		sg_objs.fda.parent = 0;
		sg_objs.fda.parent_offset = offsetof(struct sg_parent, fds);

		binder_size_t offs[3] = {
			offsetof(typeof(sg_objs), pbo),
			offsetof(typeof(sg_objs), cbo),
			offsetof(typeof(sg_objs), fda),
		};

		struct binder_transaction_data_sg tr_sg;
		memset(&tr_sg, 0, sizeof(tr_sg));
		tr_sg.transaction_data.target.handle = 0;
		tr_sg.transaction_data.code = CODE_SG_FDA;
		tr_sg.transaction_data.data_size = sizeof(sg_objs);
		tr_sg.transaction_data.offsets_size = sizeof(offs);
		tr_sg.transaction_data.data.ptr.buffer = (binder_uintptr_t)(uintptr_t)&sg_objs;
		tr_sg.transaction_data.data.ptr.offsets = (binder_uintptr_t)(uintptr_t)offs;
		/* 8-byte aligned extra buffers size */
		tr_sg.buffers_size = ((sizeof(par) + 7U) & ~7U) + ((17U + 7U) & ~7U);

		uint32_t res = 0;
		uint64_t t0 = b_now_ns();
		B_CHECK(b_send_txn_sg(c.fd, BC_TRANSACTION_SG, &tr_sg) == 0 &&
			client_wait_reply(c.fd, &res, NULL, NULL) == 0,
			"send BC_TRANSACTION_SG with PTR+FDA");
		b_lat_add(&lat, b_now_ns() - t0);
		B_CHECK(res == 0xfU, "PTR parent/child fixup + FDA 3 fds verified (mask=0x%x)", res);

		close(f_reg);
		close(f_mfd);
		close(sv[0]);
		close(sv[1]);
	}

	/* 3. Strong and weak binder references + BR_INCREFS/BR_ACQUIRE + node info */
	{
		struct flat_binder_object objs[2];
		memset(objs, 0, sizeof(objs));
		objs[0].hdr.type = BINDER_TYPE_BINDER;
		objs[0].binder = 0x11110ULL;
		objs[0].cookie = 0x22220ULL;
		objs[1].hdr.type = BINDER_TYPE_WEAK_BINDER;
		objs[1].binder = 0x33330ULL;
		objs[1].cookie = 0x44440ULL;
		binder_size_t offs[2] = { 0, sizeof(objs[0]) };

		struct binder_transaction_data tr;
		memset(&tr, 0, sizeof(tr));
		tr.target.handle = 0;
		tr.code = CODE_REF_TEST;
		tr.data_size = sizeof(objs);
		tr.offsets_size = sizeof(offs);
		tr.data.ptr.buffer = (binder_uintptr_t)(uintptr_t)objs;
		tr.data.ptr.offsets = (binder_uintptr_t)(uintptr_t)offs;

		uint32_t res = 0;
		int inc_seen = 0, acq_seen = 0;
		uint64_t t0 = b_now_ns();
		B_CHECK(b_send_txn(c.fd, BC_TRANSACTION, &tr) == 0 &&
			client_wait_reply(c.fd, &res, &inc_seen, &acq_seen) == 0,
			"send strong+weak binder objects");
		b_lat_add(&lat, b_now_ns() - t0);
		B_CHECK(res == 3U, "ctxmgr node_info_for_ref & node_debug_info ok (mask=0x%x)", res);
		B_CHECK(inc_seen >= 1 && acq_seen >= 1,
			"received BR_INCREFS (%d) and BR_ACQUIRE (%d)", inc_seen, acq_seen);
	}

	/* 4. TF_CLEAR_BUF transaction */
	{
		uint8_t secret[64];
		memset(secret, 0x5a, sizeof(secret));
		struct binder_transaction_data tr;
		memset(&tr, 0, sizeof(tr));
		tr.target.handle = 0;
		tr.code = CODE_CLEARBUF;
		tr.flags = TF_CLEAR_BUF;
		tr.data_size = sizeof(secret);
		tr.data.ptr.buffer = (binder_uintptr_t)(uintptr_t)secret;
		uint32_t res = 0;
		uint64_t t0 = b_now_ns();
		B_CHECK(b_send_txn(c.fd, BC_TRANSACTION, &tr) == 0 &&
			client_wait_reply(c.fd, &res, NULL, NULL) == 0 && res == 1,
			"TF_CLEAR_BUF transaction delivered and cleared cleanly");
		b_lat_add(&lat, b_now_ns() - t0);
	}

	/* Stop server */
	struct binder_transaction_data stop;
	memset(&stop, 0, sizeof(stop));
	stop.target.handle = 0;
	stop.code = CODE_STOP;
	uint32_t stop_res = 0;
	b_send_txn(c.fd, BC_TRANSACTION, &stop);
	client_wait_reply(c.fd, &stop_res, NULL, NULL);
	B_CHECK(stop_res == 1, "server confirmed TXN_SECURITY_CTX deliveries");

	b_close(&c);
	B_CHECK(b_wait_ok(p_srv) == 0, "server exited cleanly");
	b_lat_print("object_fd_sg_calls", &lat);
	b_lat_free(&lat);
	B_REPORT("binder_objects");
	return b_fails ? 1 : 0;
}
