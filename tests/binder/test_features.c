/* SPDX-License-Identifier: GPL-2.0-or-later
 * Guest test for death notifications, BINDER_FREEZE / BINDER_GET_FROZEN_INFO /
 * freeze notifications, BINDER_ENABLE_ONEWAY_SPAM_DETECTION, and
 * BINDER_GET_EXTENDED_ERROR.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include "binder_util.h"
#include <signal.h>

#define DEV_DEATH  "/dev/binderfs/feat_death"
#define DEV_FREEZE "/dev/binderfs/feat_freeze"
#define DEV_SPAM   "/dev/binderfs/feat_spam"

#define RDY_DEATH  "/tmp/b_feat_death.rdy"
#define RDY_FREEZE "/tmp/b_feat_freeze.rdy"
#define RDY_SPAM   "/tmp/b_feat_spam.rdy"
#define GO_SPAM    "/tmp/b_feat_spam.go"

enum {
	CODE_PING    = 1,
	CODE_GET_OBJ = 2,
	CODE_OW      = 3,
	CODE_OW_CNT  = 4,
	CODE_STOP    = 99,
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

static int wait_for_br(int fd, uint32_t want_cmd, uint64_t *out_u64, uint32_t *out_u32)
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
			case BR_SPAWN_LOOPER:
				break;
			case BR_TRANSACTION_COMPLETE:
			case BR_DEAD_REPLY:
			case BR_FAILED_REPLY:
			case BR_FROZEN_REPLY:
			case BR_ONEWAY_SPAM_SUSPECT:
			case BR_TRANSACTION_PENDING_FROZEN:
				if (cmd == want_cmd)
					return 0;
				break;
			case BR_INCREFS:
			case BR_ACQUIRE:
			case BR_RELEASE:
			case BR_DECREFS: {
				struct binder_ptr_cookie pc;
				memcpy(&pc, rbuf + off, sizeof(pc));
				off += sizeof(pc);
				if (cmd == BR_INCREFS)
					b_send_ptr_cookie(fd, BC_INCREFS_DONE, pc.ptr, pc.cookie);
				else if (cmd == BR_ACQUIRE)
					b_send_ptr_cookie(fd, BC_ACQUIRE_DONE, pc.ptr, pc.cookie);
				break;
			}
			case BR_DEAD_BINDER:
			case BR_CLEAR_DEATH_NOTIFICATION_DONE:
			case BR_CLEAR_FREEZE_NOTIFICATION_DONE: {
				binder_uintptr_t cookie;
				memcpy(&cookie, rbuf + off, sizeof(cookie));
				off += sizeof(cookie);
				if (cmd == BR_DEAD_BINDER) {
					struct __attribute__((packed)) {
						uint32_t c;
						binder_uintptr_t ck;
					} done = { BC_DEAD_BINDER_DONE, cookie };
					b_write_read(fd, &done, sizeof(done), NULL, 0, NULL, NULL);
				}
				if (cmd == want_cmd) {
					if (out_u64)
						*out_u64 = (uint64_t)cookie;
					return 0;
				}
				break;
			}
			case BR_FROZEN_BINDER: {
				struct binder_frozen_state_info fsi;
				memcpy(&fsi, rbuf + off, sizeof(fsi));
				off += sizeof(fsi);
				struct __attribute__((packed)) {
					uint32_t c;
					binder_uintptr_t ck;
				} done = { BC_FREEZE_NOTIFICATION_DONE, fsi.cookie };
				b_write_read(fd, &done, sizeof(done), NULL, 0, NULL, NULL);
				if (cmd == want_cmd) {
					if (out_u64)
						*out_u64 = (uint64_t)fsi.cookie;
					if (out_u32)
						*out_u32 = fsi.is_frozen;
					return 0;
				}
				break;
			}
			case BR_REPLY: {
				struct binder_transaction_data tr;
				memcpy(&tr, rbuf + off, sizeof(tr));
				off += sizeof(tr);
				if (cmd == want_cmd) {
					if (out_u32 && tr.data_size >= sizeof(uint32_t))
						memcpy(out_u32, (const void *)(uintptr_t)tr.data.ptr.buffer,
						       sizeof(uint32_t));
					if (out_u64 && tr.offsets_size >= sizeof(binder_size_t)) {
						const binder_size_t *offs =
							(const binder_size_t *)(uintptr_t)tr.data.ptr.offsets;
						const struct flat_binder_object *fbo =
							(const struct flat_binder_object *)((const uint8_t *)(uintptr_t)
							tr.data.ptr.buffer + offs[0]);
						*out_u64 = fbo->handle;
						/* Acquire ref BEFORE freeing buffer so handle stays alive. */
						b_send_handle_cmd(fd, BC_ACQUIRE, fbo->handle);
					}
					b_free_buffer(fd, tr.data.ptr.buffer);
					return 0;
				}
				b_free_buffer(fd, tr.data.ptr.buffer);
				break;
			}
			default:
				break;
			}
		}
	}
}

static int srv_death_run(void)
{
	struct b_ctx c;
	if (b_open(&c, DEV_DEATH, 64 * 1024) < 0)
		return 1;
	if (ioctl(c.fd, BINDER_SET_CONTEXT_MGR, 0) < 0)
		return 2;
	if (b_enter_looper(c.fd) < 0)
		return 3;
	b_touch_file(RDY_DEATH);

	uint8_t rbuf[4096];
	for (;;) {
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
				struct flat_binder_object fbo;
				binder_size_t fo = 0;
				memset(&rep, 0, sizeof(rep));
				if (tr.code == CODE_GET_OBJ) {
					memset(&fbo, 0, sizeof(fbo));
					fbo.hdr.type = BINDER_TYPE_BINDER;
					fbo.binder = 0x9000ULL;
					fbo.cookie = 0x9001ULL;
					rep.data_size = sizeof(fbo);
					rep.offsets_size = sizeof(fo);
					rep.data.ptr.buffer = (binder_uintptr_t)(uintptr_t)&fbo;
					rep.data.ptr.offsets = (binder_uintptr_t)(uintptr_t)&fo;
				}
				b_send_txn(c.fd, BC_REPLY, &rep);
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

static int srv_freeze_run(void)
{
	struct b_ctx c;
	if (b_open(&c, DEV_FREEZE, 64 * 1024) < 0)
		return 1;
	if (ioctl(c.fd, BINDER_SET_CONTEXT_MGR, 0) < 0)
		return 2;
	if (b_enter_looper(c.fd) < 0)
		return 3;
	b_touch_file(RDY_FREEZE);

	uint32_t ow_cnt = 0;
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
				if (tr.code == CODE_OW) {
					ow_cnt++;
				} else if (tr.code == CODE_OW_CNT) {
					rep.data_size = sizeof(ow_cnt);
					rep.data.ptr.buffer = (binder_uintptr_t)(uintptr_t)&ow_cnt;
					b_send_txn(c.fd, BC_REPLY, &rep);
				} else if (tr.code == CODE_PING) {
					uint32_t ok = 42;
					rep.data_size = sizeof(ok);
					rep.data.ptr.buffer = (binder_uintptr_t)(uintptr_t)&ok;
					b_send_txn(c.fd, BC_REPLY, &rep);
				} else if (tr.code == CODE_STOP) {
					uint32_t ok = 1;
					rep.data_size = sizeof(ok);
					rep.data.ptr.buffer = (binder_uintptr_t)(uintptr_t)&ok;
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

static int srv_spam_run(void)
{
	struct b_ctx c;
	/* Small 64 KiB buffer -> 32 KiB async space; intentionally don't drain until GO_SPAM. */
	if (b_open(&c, DEV_SPAM, 64 * 1024) < 0)
		return 1;
	if (ioctl(c.fd, BINDER_SET_CONTEXT_MGR, 0) < 0)
		return 2;
	b_touch_file(RDY_SPAM);
	b_wait_file(GO_SPAM, 10000);
	b_close(&c);
	return 0;
}

int main(int argc, char **argv)
{
	if (argc >= 2 && strcmp(argv[1], "--death") == 0)
		return srv_death_run();
	if (argc >= 2 && strcmp(argv[1], "--freeze") == 0)
		return srv_freeze_run();
	if (argc >= 2 && strcmp(argv[1], "--spam") == 0)
		return srv_spam_run();

	printf("TEST binder_features: death notify, BINDER_FREEZE, oneway spam, extended error\n");
	fflush(stdout);
	B_CHECK(b_mount_binderfs() == 0, "mount binderfs");
	create_dev("feat_death");
	create_dev("feat_freeze");
	create_dev("feat_spam");
	unlink(RDY_DEATH);
	unlink(RDY_FREEZE);
	unlink(RDY_SPAM);
	unlink(GO_SPAM);

	struct b_lat lat;
	b_lat_init(&lat, 128);

	/* 1. Death notifications (request, clear, and real SIGKILL delivery) */
	{
		pid_t srv = b_spawn(argv[0], "--death", NULL, NULL);
		B_CHECK(srv > 0 && b_wait_file(RDY_DEATH, 5000) == 0, "death server started");
		struct b_ctx c;
		B_CHECK(b_open(&c, DEV_DEATH, 64 * 1024) == 0, "open death dev");
		B_CHECK(b_enter_looper(c.fd) == 0, "enter looper");
		B_CHECK(b_send_handle_cmd(c.fd, BC_ACQUIRE, 0) == 0, "acquire handle 0");

		/* Fetch a second node handle to test BC_CLEAR_DEATH_NOTIFICATION */
		struct binder_transaction_data tr;
		memset(&tr, 0, sizeof(tr));
		tr.target.handle = 0;
		tr.code = CODE_GET_OBJ;
		uint64_t h2 = 0;
		B_CHECK(b_send_txn(c.fd, BC_TRANSACTION, &tr) == 0 &&
			wait_for_br(c.fd, BR_REPLY, &h2, NULL) == 0 && h2 != 0,
			"got second handle %llu", (unsigned long long)h2);

		/* Request + clear death notification on handle 2 */
		B_CHECK(b_send_handle_cookie(c.fd, BC_REQUEST_DEATH_NOTIFICATION, (uint32_t)h2, 0xc1ea0002ULL) == 0,
			"request death notify on h2");
		B_CHECK(b_send_handle_cookie(c.fd, BC_CLEAR_DEATH_NOTIFICATION, (uint32_t)h2, 0xc1ea0002ULL) == 0,
			"clear death notify on h2");
		uint64_t cleared_ck = 0;
		B_CHECK(wait_for_br(c.fd, BR_CLEAR_DEATH_NOTIFICATION_DONE, &cleared_ck, NULL) == 0 &&
			cleared_ck == 0xc1ea0002ULL,
			"received BR_CLEAR_DEATH_NOTIFICATION_DONE (0x%llx)", (unsigned long long)cleared_ck);

		/* Request death notification on handle 0, kill server, verify BR_DEAD_BINDER */
		B_CHECK(b_send_handle_cookie(c.fd, BC_REQUEST_DEATH_NOTIFICATION, 0, 0xdead0001ULL) == 0,
			"request death notify on handle 0");
		uint64_t t0 = b_now_ns();
		B_CHECK(kill(srv, SIGKILL) == 0, "SIGKILL death server");
		uint64_t dead_ck = 0;
		B_CHECK(wait_for_br(c.fd, BR_DEAD_BINDER, &dead_ck, NULL) == 0 && dead_ck == 0xdead0001ULL,
			"received BR_DEAD_BINDER cookie=0x%llx", (unsigned long long)dead_ck);
		b_lat_add(&lat, b_now_ns() - t0);

		int st = 0;
		waitpid(srv, &st, 0);
		b_close(&c);
	}

	/* 2. BINDER_FREEZE, BINDER_GET_FROZEN_INFO, freeze notifications */
	{
		pid_t srv = b_spawn(argv[0], "--freeze", NULL, NULL);
		B_CHECK(srv > 0 && b_wait_file(RDY_FREEZE, 5000) == 0, "freeze server started");
		struct b_ctx c;
		B_CHECK(b_open(&c, DEV_FREEZE, 64 * 1024) == 0, "open freeze dev");
		B_CHECK(b_enter_looper(c.fd) == 0, "enter looper");
		B_CHECK(b_send_handle_cmd(c.fd, BC_ACQUIRE, 0) == 0, "acquire handle 0");

		/* Register freeze notification -> immediate unfrozen state report */
		B_CHECK(b_send_handle_cookie(c.fd, BC_REQUEST_FREEZE_NOTIFICATION, 0, 0xf2ee0001ULL) == 0,
			"BC_REQUEST_FREEZE_NOTIFICATION");
		uint64_t fck = 0;
		uint32_t is_frz = 99;
		B_CHECK(wait_for_br(c.fd, BR_FROZEN_BINDER, &fck, &is_frz) == 0 &&
			fck == 0xf2ee0001ULL && is_frz == 0,
			"initial BR_FROZEN_BINDER is_frozen=%u", is_frz);

		/* Freeze server */
		struct binder_freeze_info fi = { .pid = (uint32_t)srv, .enable = 1, .timeout_ms = 200 };
		uint64_t t0 = b_now_ns();
		B_CHECK(ioctl(c.fd, BINDER_FREEZE, &fi) == 0, "BINDER_FREEZE enable=1");
		b_lat_add(&lat, b_now_ns() - t0);
		B_CHECK(wait_for_br(c.fd, BR_FROZEN_BINDER, &fck, &is_frz) == 0 &&
			fck == 0xf2ee0001ULL && is_frz == 1,
			"BR_FROZEN_BINDER is_frozen=%u after freeze", is_frz);

		/* Sync call to frozen server -> BR_FROZEN_REPLY */
		struct binder_transaction_data tr;
		memset(&tr, 0, sizeof(tr));
		tr.target.handle = 0;
		tr.code = CODE_PING;
		B_CHECK(b_send_txn(c.fd, BC_TRANSACTION, &tr) == 0 &&
			wait_for_br(c.fd, BR_FROZEN_REPLY, NULL, NULL) == 0,
			"sync call to frozen server yields BR_FROZEN_REPLY");

		/* Async call to frozen server -> BR_TRANSACTION_PENDING_FROZEN */
		memset(&tr, 0, sizeof(tr));
		tr.target.handle = 0;
		tr.code = CODE_OW;
		tr.flags = TF_ONE_WAY;
		B_CHECK(b_send_txn(c.fd, BC_TRANSACTION, &tr) == 0 &&
			wait_for_br(c.fd, BR_TRANSACTION_PENDING_FROZEN, NULL, NULL) == 0,
			"oneway call to frozen server yields BR_TRANSACTION_PENDING_FROZEN");

		/* BINDER_GET_FROZEN_INFO must report both sync_recv and async_recv */
		struct binder_frozen_status_info fstat;
		memset(&fstat, 0, sizeof(fstat));
		fstat.pid = (uint32_t)srv;
		B_CHECK(ioctl(c.fd, BINDER_GET_FROZEN_INFO, &fstat) == 0 &&
			(fstat.sync_recv & 1U) != 0 && fstat.async_recv != 0,
			"BINDER_GET_FROZEN_INFO sync_recv=0x%x async_recv=0x%x",
			fstat.sync_recv, fstat.async_recv);

		/* Unfreeze server */
		fi.enable = 0;
		fi.timeout_ms = 0;
		B_CHECK(ioctl(c.fd, BINDER_FREEZE, &fi) == 0, "BINDER_FREEZE enable=0");
		B_CHECK(wait_for_br(c.fd, BR_FROZEN_BINDER, &fck, &is_frz) == 0 &&
			fck == 0xf2ee0001ULL && is_frz == 0,
			"BR_FROZEN_BINDER is_frozen=%u after unfreeze", is_frz);

		/* Clear freeze notification */
		B_CHECK(b_send_handle_cookie(c.fd, BC_CLEAR_FREEZE_NOTIFICATION, 0, 0xf2ee0001ULL) == 0 &&
			wait_for_br(c.fd, BR_CLEAR_FREEZE_NOTIFICATION_DONE, &fck, NULL) == 0 &&
			fck == 0xf2ee0001ULL,
			"BR_CLEAR_FREEZE_NOTIFICATION_DONE received");

		/* Verify queued async transaction was delivered once unfrozen */
		memset(&tr, 0, sizeof(tr));
		tr.target.handle = 0;
		tr.code = CODE_OW_CNT;
		uint32_t ow_cnt = 0;
		B_CHECK(b_send_txn(c.fd, BC_TRANSACTION, &tr) == 0 &&
			wait_for_br(c.fd, BR_REPLY, NULL, &ow_cnt) == 0 && ow_cnt == 1,
			"pending oneway delivered after unfreeze (ow_cnt=%u)", ow_cnt);

		/* Stop freeze server */
		tr.code = CODE_STOP;
		b_send_txn(c.fd, BC_TRANSACTION, &tr);
		wait_for_br(c.fd, BR_REPLY, NULL, NULL);
		b_close(&c);
		B_CHECK(b_wait_ok(srv) == 0, "freeze server exited cleanly");
	}

	/* 3. BINDER_ENABLE_ONEWAY_SPAM_DETECTION + BINDER_GET_EXTENDED_ERROR (-ENOSPC) */
	{
		pid_t srv = b_spawn(argv[0], "--spam", NULL, NULL);
		B_CHECK(srv > 0 && b_wait_file(RDY_SPAM, 5000) == 0, "spam server started");
		struct b_ctx c;
		B_CHECK(b_open(&c, DEV_SPAM, 64 * 1024) == 0, "open spam dev");
		B_CHECK(b_enter_looper(c.fd) == 0, "enter looper");
		uint32_t enable = 1;
		B_CHECK(ioctl(c.fd, BINDER_ENABLE_ONEWAY_SPAM_DETECTION, &enable) == 0,
			"BINDER_ENABLE_ONEWAY_SPAM_DETECTION=1");

		uint8_t payload[512];
		memset(payload, 0xaa, sizeof(payload));
		int got_spam = 0;
		int got_enospc = 0;
		uint8_t rbuf[256];

		/* Server has 32 KiB async space. Sending 512 B chunks fills >80% at ~52 msgs
		 * (triggering BR_ONEWAY_SPAM_SUSPECT) and overflows at ~65 msgs (-ENOSPC). */
		for (int i = 0; i < 80; i++) {
			struct __attribute__((packed)) {
				uint32_t cmd;
				struct binder_transaction_data tr;
			} msg;
			memset(&msg, 0, sizeof(msg));
			msg.cmd = BC_TRANSACTION;
			msg.tr.target.handle = 0;
			msg.tr.code = CODE_OW;
			msg.tr.flags = TF_ONE_WAY;
			msg.tr.data_size = sizeof(payload);
			msg.tr.data.ptr.buffer = (binder_uintptr_t)(uintptr_t)payload;

			size_t rcons = 0;
			uint64_t t0 = b_now_ns();
			if (b_write_read(c.fd, &msg, sizeof(msg), rbuf, sizeof(rbuf), NULL, &rcons) < 0)
				break;
			b_lat_add(&lat, b_now_ns() - t0);
			size_t off = 0;
			while (off + sizeof(uint32_t) <= rcons) {
				uint32_t cmd;
				memcpy(&cmd, rbuf + off, sizeof(cmd));
				off += sizeof(cmd);
				if (cmd == BR_ONEWAY_SPAM_SUSPECT) {
					got_spam = 1;
				} else if (cmd == BR_FAILED_REPLY) {
					struct binder_extended_error ee;
					memset(&ee, 0, sizeof(ee));
					if (ioctl(c.fd, BINDER_GET_EXTENDED_ERROR, &ee) == 0 &&
					    ee.command == BR_FAILED_REPLY && ee.param == -ENOSPC)
						got_enospc = 1;
				}
			}
			if (got_spam && got_enospc)
				break;
		}
		B_CHECK(got_spam, "received BR_ONEWAY_SPAM_SUSPECT");
		B_CHECK(got_enospc, "async overflow gave BR_FAILED_REPLY + extended error -ENOSPC");

		b_touch_file(GO_SPAM);
		b_close(&c);
		B_CHECK(b_wait_ok(srv) == 0, "spam server exited cleanly");
	}

	b_lat_print("feature_ops", &lat);
	b_lat_free(&lat);
	B_REPORT("binder_features");
	return b_fails ? 1 : 0;
}
