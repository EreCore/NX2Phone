/* SPDX-License-Identifier: GPL-2.0-or-later
 * Guest IPC stress test: custom context manager, 10,000 sync calls with
 * checksums (0..500 KiB), 10,000 oneway calls, and nested A->B->A calls.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include "binder_util.h"

#define CTXMGR_READY  "/tmp/b_ipc_ctx.ready"
#define SERVER_READY  "/tmp/b_ipc_srv.ready"

enum {
	CODE_REG_SVC = 1,
	CODE_GET_SVC = 2,
	CODE_STOP    = 99,
	CODE_ECHO    = 10,
	CODE_ONEWAY  = 11,
	CODE_OW_STAT = 12,
	CODE_NESTED  = 13,
	CODE_CB_PING = 14,
};

struct msg_hdr {
	uint32_t seq;
	uint32_t payload_len;
	uint64_t hash;
};

struct ow_stat_reply {
	uint32_t count;
	uint32_t bad_hash;
};

/* Handle a single read buffer of BR_* commands; return 1 if stop requested. */
static int ctxmgr_run(void)
{
	struct b_ctx c;
	if (b_open(&c, B_DEV, B_VM_SIZE) < 0)
		return 1;
	if (ioctl(c.fd, BINDER_SET_CONTEXT_MGR, 0) < 0)
		return 2;
	if (b_enter_looper(c.fd) < 0)
		return 3;
	b_touch_file(CTXMGR_READY);

	uint32_t svc_handle = 0;
	int have_svc = 0;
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
				if (cmd == BR_INCREFS)
					b_send_ptr_cookie(c.fd, BC_INCREFS_DONE, pc.ptr, pc.cookie);
				else if (cmd == BR_ACQUIRE)
					b_send_ptr_cookie(c.fd, BC_ACQUIRE_DONE, pc.ptr, pc.cookie);
				break;
			}
			case BR_TRANSACTION: {
				struct binder_transaction_data tr;
				memcpy(&tr, rbuf + off, sizeof(tr));
				off += sizeof(tr);
				struct binder_transaction_data rep;
				memset(&rep, 0, sizeof(rep));
				if (tr.code == CODE_REG_SVC && tr.offsets_size >= sizeof(binder_size_t)) {
					const binder_size_t *offs = (const binder_size_t *)(uintptr_t)tr.data.ptr.offsets;
					const struct flat_binder_object *fbo =
						(const struct flat_binder_object *)((const uint8_t *)(uintptr_t)tr.data.ptr.buffer + offs[0]);
					svc_handle = fbo->handle;
					have_svc = 1;
					b_send_handle_cmd(c.fd, BC_ACQUIRE, svc_handle);
					uint32_t ok = 1;
					rep.data_size = sizeof(ok);
					rep.data.ptr.buffer = (binder_uintptr_t)(uintptr_t)&ok;
					b_send_txn(c.fd, BC_REPLY, &rep);
				} else if (tr.code == CODE_GET_SVC && have_svc) {
					struct flat_binder_object fbo;
					memset(&fbo, 0, sizeof(fbo));
					fbo.hdr.type = BINDER_TYPE_HANDLE;
					fbo.handle = svc_handle;
					binder_size_t foff = 0;
					rep.data_size = sizeof(fbo);
					rep.offsets_size = sizeof(foff);
					rep.data.ptr.buffer = (binder_uintptr_t)(uintptr_t)&fbo;
					rep.data.ptr.offsets = (binder_uintptr_t)(uintptr_t)&foff;
					b_send_txn(c.fd, BC_REPLY, &rep);
				} else if (tr.code == CODE_STOP) {
					uint32_t ok = 1;
					rep.data_size = sizeof(ok);
					rep.data.ptr.buffer = (binder_uintptr_t)(uintptr_t)&ok;
					b_send_txn(c.fd, BC_REPLY, &rep);
					running = 0;
				} else {
					b_send_txn(c.fd, BC_REPLY, &rep);
				}
				b_free_buffer(c.fd, tr.data.ptr.buffer);
				break;
			}
			default:
				break;
			}
		}
	}
	if (have_svc)
		b_send_handle_cmd(c.fd, BC_RELEASE, svc_handle);
	b_close(&c);
	return 0;
}

static int read_reply(int fd, void *out_buf, size_t *out_len, uint32_t *out_handle, uint32_t *out_br)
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
				if (cmd == BR_INCREFS)
					b_send_ptr_cookie(fd, BC_INCREFS_DONE, pc.ptr, pc.cookie);
				else if (cmd == BR_ACQUIRE)
					b_send_ptr_cookie(fd, BC_ACQUIRE_DONE, pc.ptr, pc.cookie);
				break;
			}
			case BR_TRANSACTION: {
				/* Nested callback A -> B -> A arriving while A waits for B's reply! */
				struct binder_transaction_data tr;
				memcpy(&tr, rbuf + off, sizeof(tr));
				off += sizeof(tr);
				struct binder_transaction_data rep;
				memset(&rep, 0, sizeof(rep));
				uint64_t val = 0;
				if (tr.code == CODE_CB_PING && tr.data_size >= sizeof(uint64_t)) {
					memcpy(&val, (const void *)(uintptr_t)tr.data.ptr.buffer, sizeof(val));
					val ^= 0x5a5a5a5a5a5a5a5aULL;
				}
				rep.data_size = sizeof(val);
				rep.data.ptr.buffer = (binder_uintptr_t)(uintptr_t)&val;
				b_send_txn(fd, BC_REPLY, &rep);
				b_free_buffer(fd, tr.data.ptr.buffer);
				break;
			}
			case BR_REPLY: {
				struct binder_transaction_data tr;
				memcpy(&tr, rbuf + off, sizeof(tr));
				off += sizeof(tr);
				if (out_br)
					*out_br = BR_REPLY;
				if (out_buf && out_len) {
					size_t cp = tr.data_size < *out_len ? (size_t)tr.data_size : *out_len;
					if (cp)
						memcpy(out_buf, (const void *)(uintptr_t)tr.data.ptr.buffer, cp);
					*out_len = (size_t)tr.data_size;
				}
				if (out_handle && tr.offsets_size >= sizeof(binder_size_t)) {
					const binder_size_t *offs = (const binder_size_t *)(uintptr_t)tr.data.ptr.offsets;
					const struct flat_binder_object *fbo =
						(const struct flat_binder_object *)((const uint8_t *)(uintptr_t)tr.data.ptr.buffer + offs[0]);
					*out_handle = fbo->handle;
					/* Acquire strong ref BEFORE freeing buffer so handle stays alive. */
					b_send_handle_cmd(fd, BC_ACQUIRE, *out_handle);
				}
				b_free_buffer(fd, tr.data.ptr.buffer);
				return 0;
			}
			case BR_DEAD_REPLY:
			case BR_FAILED_REPLY:
			case BR_FROZEN_REPLY:
				if (out_br)
					*out_br = cmd;
				return -1;
			default:
				break;
			}
		}
	}
}

static int server_run(void)
{
	if (b_wait_file(CTXMGR_READY, 5000) < 0)
		return 1;
	struct b_ctx c;
	/* 2 MiB buffer so 500 KiB sync payloads + replies fit easily. */
	if (b_open(&c, B_DEV, 2 * 1024 * 1024) < 0)
		return 2;
	if (b_enter_looper(c.fd) < 0)
		return 3;

	/* Register our local node with context manager (handle 0). */
	struct flat_binder_object fbo;
	memset(&fbo, 0, sizeof(fbo));
	fbo.hdr.type = BINDER_TYPE_BINDER;
	fbo.flags = FLAT_BINDER_FLAG_ACCEPTS_FDS;
	fbo.binder = 0x10000ULL;
	fbo.cookie = 0x20000ULL;
	binder_size_t foff = 0;

	struct binder_transaction_data reg;
	memset(&reg, 0, sizeof(reg));
	reg.target.handle = 0;
	reg.code = CODE_REG_SVC;
	reg.data_size = sizeof(fbo);
	reg.offsets_size = sizeof(foff);
	reg.data.ptr.buffer = (binder_uintptr_t)(uintptr_t)&fbo;
	reg.data.ptr.offsets = (binder_uintptr_t)(uintptr_t)&foff;
	if (b_send_txn(c.fd, BC_TRANSACTION, &reg) < 0)
		return 4;
	uint32_t ack = 0;
	size_t ack_len = sizeof(ack);
	if (read_reply(c.fd, &ack, &ack_len, NULL, NULL) < 0 || ack != 1)
		return 5;
	b_touch_file(SERVER_READY);

	uint32_t ow_count = 0, ow_bad = 0;
	uint8_t rbuf[4096];
	uint8_t *scratch = (uint8_t *)malloc(512 * 1024 + sizeof(struct msg_hdr));
	if (!scratch)
		return 6;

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
				if (cmd == BR_INCREFS)
					b_send_ptr_cookie(c.fd, BC_INCREFS_DONE, pc.ptr, pc.cookie);
				else if (cmd == BR_ACQUIRE)
					b_send_ptr_cookie(c.fd, BC_ACQUIRE_DONE, pc.ptr, pc.cookie);
				break;
			}
			case BR_TRANSACTION: {
				struct binder_transaction_data tr;
				memcpy(&tr, rbuf + off, sizeof(tr));
				off += sizeof(tr);
				const uint8_t *in = (const uint8_t *)(uintptr_t)tr.data.ptr.buffer;
				struct binder_transaction_data rep;
				memset(&rep, 0, sizeof(rep));

				if (tr.code == CODE_ECHO) {
					if (tr.data_size >= sizeof(struct msg_hdr)) {
						struct msg_hdr h;
						memcpy(&h, in, sizeof(h));
						uint64_t calc = b_fnv1a(in + sizeof(h), h.payload_len);
						if (h.payload_len != tr.data_size - sizeof(h) || calc != h.hash)
							h.hash = ~calc;
						memcpy(scratch, &h, sizeof(h));
						if (h.payload_len)
							memcpy(scratch + sizeof(h), in + sizeof(h), h.payload_len);
						rep.data_size = sizeof(h) + h.payload_len;
						rep.data.ptr.buffer = (binder_uintptr_t)(uintptr_t)scratch;
					} else {
						/* 0-byte payload echo */
						rep.data_size = 0;
					}
					b_send_txn(c.fd, BC_REPLY, &rep);
				} else if (tr.code == CODE_ONEWAY) {
					ow_count++;
					if (tr.data_size >= sizeof(struct msg_hdr)) {
						struct msg_hdr h;
						memcpy(&h, in, sizeof(h));
						uint64_t calc = b_fnv1a(in + sizeof(h), h.payload_len);
						if (h.payload_len != tr.data_size - sizeof(h) || calc != h.hash)
							ow_bad++;
					} else {
						ow_bad++;
					}
				} else if (tr.code == CODE_OW_STAT) {
					struct ow_stat_reply sr = { ow_count, ow_bad };
					rep.data_size = sizeof(sr);
					rep.data.ptr.buffer = (binder_uintptr_t)(uintptr_t)&sr;
					b_send_txn(c.fd, BC_REPLY, &rep);
				} else if (tr.code == CODE_NESTED && tr.offsets_size >= sizeof(binder_size_t)) {
					/* B calls back into A on the same thread stack! */
					const binder_size_t *offs = (const binder_size_t *)(uintptr_t)tr.data.ptr.offsets;
					const struct flat_binder_object *cb =
						(const struct flat_binder_object *)(in + offs[0]);
					uint64_t token = 0;
					memcpy(&token, in + sizeof(struct flat_binder_object), sizeof(token));
					struct binder_transaction_data cb_tr;
					memset(&cb_tr, 0, sizeof(cb_tr));
					cb_tr.target.handle = cb->handle;
					cb_tr.code = CODE_CB_PING;
					cb_tr.data_size = sizeof(token);
					cb_tr.data.ptr.buffer = (binder_uintptr_t)(uintptr_t)&token;
					uint64_t cb_res = 0;
					size_t cb_len = sizeof(cb_res);
					if (b_send_txn(c.fd, BC_TRANSACTION, &cb_tr) == 0)
						read_reply(c.fd, &cb_res, &cb_len, NULL, NULL);
					rep.data_size = sizeof(cb_res);
					rep.data.ptr.buffer = (binder_uintptr_t)(uintptr_t)&cb_res;
					b_send_txn(c.fd, BC_REPLY, &rep);
				} else if (tr.code == CODE_STOP) {
					uint32_t ok = 1;
					rep.data_size = sizeof(ok);
					rep.data.ptr.buffer = (binder_uintptr_t)(uintptr_t)&ok;
					b_send_txn(c.fd, BC_REPLY, &rep);
					running = 0;
				}
				b_free_buffer(c.fd, tr.data.ptr.buffer);
				break;
			}
			default:
				break;
			}
		}
	}

	free(scratch);
	b_close(&c);
	return 0;
}

static int client_run(void)
{
	if (b_wait_file(SERVER_READY, 5000) < 0) {
		B_CHECK(0, "server ready timeout");
		return 1;
	}
	struct b_ctx c;
	B_CHECK(b_open(&c, B_DEV, 2 * 1024 * 1024) == 0, "client open+mmap binder (2 MiB)");
	B_CHECK(b_enter_looper(c.fd) == 0, "client BC_ENTER_LOOPER");

	/* Lookup service handle from context manager (handle 0). */
	struct binder_transaction_data get;
	memset(&get, 0, sizeof(get));
	get.target.handle = 0;
	get.code = CODE_GET_SVC;
	B_CHECK(b_send_txn(c.fd, BC_TRANSACTION, &get) == 0, "lookup service from ctxmgr");
	uint32_t svc = 0;
	B_CHECK(read_reply(c.fd, NULL, NULL, &svc, NULL) == 0 && svc != 0, "got service handle %u", svc);

	/* 1. Variable payload sizes from 0 bytes to 500 KiB with checksum verification */
	static const size_t sizes[] = { 0, 1, 64, 4096, 16384, 65536, 131072, 262144, 512000 };
	uint8_t *tx_buf = (uint8_t *)malloc(512000 + sizeof(struct msg_hdr));
	uint8_t *rx_buf = (uint8_t *)malloc(512000 + sizeof(struct msg_hdr));
	B_CHECK(tx_buf && rx_buf, "allocate 500 KiB test buffers");

	/* 0-byte transaction first */
	{
		struct binder_transaction_data tr;
		memset(&tr, 0, sizeof(tr));
		tr.target.handle = svc;
		tr.code = CODE_ECHO;
		tr.data_size = 0;
		size_t rlen = 16;
		B_CHECK(b_send_txn(c.fd, BC_TRANSACTION, &tr) == 0 &&
			read_reply(c.fd, rx_buf, &rlen, NULL, NULL) == 0 && rlen == 0,
			"0-byte sync echo transaction");
	}

	struct b_lat lat_sizes;
	b_lat_init(&lat_sizes, sizeof(sizes) / sizeof(sizes[0]));
	for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
		size_t plen = sizes[i];
		struct msg_hdr h;
		h.seq = (uint32_t)i;
		h.payload_len = (uint32_t)plen;
		b_fill_pattern(tx_buf + sizeof(h), plen, (uint32_t)(0x1234 + i));
		h.hash = b_fnv1a(tx_buf + sizeof(h), plen);
		memcpy(tx_buf, &h, sizeof(h));

		struct binder_transaction_data tr;
		memset(&tr, 0, sizeof(tr));
		tr.target.handle = svc;
		tr.code = CODE_ECHO;
		tr.data_size = sizeof(h) + plen;
		tr.data.ptr.buffer = (binder_uintptr_t)(uintptr_t)tx_buf;

		size_t rlen = sizeof(h) + plen;
		uint64_t t0 = b_now_ns();
		int ok = (b_send_txn(c.fd, BC_TRANSACTION, &tr) == 0 &&
			  read_reply(c.fd, rx_buf, &rlen, NULL, NULL) == 0);
		b_lat_add(&lat_sizes, b_now_ns() - t0);
		struct msg_hdr rh = { 0 };
		if (ok && rlen == sizeof(h) + plen)
			memcpy(&rh, rx_buf, sizeof(rh));
		uint64_t rhash = ok && rlen == sizeof(h) + plen ? b_fnv1a(rx_buf + sizeof(rh), plen) : 0;
		B_CHECK(ok && rlen == sizeof(h) + plen && rh.hash == h.hash && rhash == h.hash,
			"sync echo size=%zu bytes checksum ok", plen);
	}
	b_lat_print("sync_sizes_0_to_500k", &lat_sizes);
	b_lat_free(&lat_sizes);

	/* 2. 10,000 synchronous calls with payload + checksum */
	const int N_SYNC = 10000;
	struct b_lat lat_sync;
	b_lat_init(&lat_sync, N_SYNC);
	int sync_ok = 0;
	for (int i = 0; i < N_SYNC; i++) {
		size_t plen = 64 + ((size_t)i & 127U);
		struct msg_hdr h;
		h.seq = (uint32_t)i;
		h.payload_len = (uint32_t)plen;
		b_fill_pattern(tx_buf + sizeof(h), plen, (uint32_t)i);
		h.hash = b_fnv1a(tx_buf + sizeof(h), plen);
		memcpy(tx_buf, &h, sizeof(h));

		struct binder_transaction_data tr;
		memset(&tr, 0, sizeof(tr));
		tr.target.handle = svc;
		tr.code = CODE_ECHO;
		tr.data_size = sizeof(h) + plen;
		tr.data.ptr.buffer = (binder_uintptr_t)(uintptr_t)tx_buf;

		size_t rlen = sizeof(h) + plen;
		uint64_t t0 = b_now_ns();
		int r = b_send_txn(c.fd, BC_TRANSACTION, &tr);
		if (r == 0)
			r = read_reply(c.fd, rx_buf, &rlen, NULL, NULL);
		b_lat_add(&lat_sync, b_now_ns() - t0);
		if (r == 0 && rlen == sizeof(h) + plen) {
			struct msg_hdr rh;
			memcpy(&rh, rx_buf, sizeof(rh));
			if (rh.hash == h.hash && b_fnv1a(rx_buf + sizeof(rh), plen) == h.hash)
				sync_ok++;
		}
	}
	B_CHECK(sync_ok == N_SYNC, "10,000 sync checksummed calls (%d/%d ok)", sync_ok, N_SYNC);
	b_lat_print("sync_10000", &lat_sync);
	b_lat_free(&lat_sync);

	/* 3. 10,000 oneway calls with checksum (periodic sync fence so async pool drains cleanly) */
	const int N_OW = 10000;
	struct b_lat lat_ow;
	b_lat_init(&lat_ow, N_OW);
	int ow_sent = 0;
	uint8_t crbuf[256];
	for (int i = 0; i < N_OW; i++) {
		size_t plen = 48;
		struct msg_hdr h;
		h.seq = (uint32_t)i;
		h.payload_len = (uint32_t)plen;
		b_fill_pattern(tx_buf + sizeof(h), plen, (uint32_t)(0x77770000U + i));
		h.hash = b_fnv1a(tx_buf + sizeof(h), plen);
		memcpy(tx_buf, &h, sizeof(h));

		struct __attribute__((packed)) {
			uint32_t cmd;
			struct binder_transaction_data tr;
		} msg;
		memset(&msg, 0, sizeof(msg));
		msg.cmd = BC_TRANSACTION;
		msg.tr.target.handle = svc;
		msg.tr.code = CODE_ONEWAY;
		msg.tr.flags = TF_ONE_WAY;
		msg.tr.data_size = sizeof(h) + plen;
		msg.tr.data.ptr.buffer = (binder_uintptr_t)(uintptr_t)tx_buf;

		size_t rcons = 0;
		uint64_t t0 = b_now_ns();
		int r = b_write_read(c.fd, &msg, sizeof(msg), crbuf, sizeof(crbuf), NULL, &rcons);
		b_lat_add(&lat_ow, b_now_ns() - t0);
		if (r == 0)
			ow_sent++;

		/* Every 200 oneway calls, query server stats so async queue never overflows. */
		if (((i + 1) % 200) == 0) {
			struct binder_transaction_data st_tr;
			memset(&st_tr, 0, sizeof(st_tr));
			st_tr.target.handle = svc;
			st_tr.code = CODE_OW_STAT;
			struct ow_stat_reply sr = { 0, 0 };
			size_t slen = sizeof(sr);
			if (b_send_txn(c.fd, BC_TRANSACTION, &st_tr) == 0)
				read_reply(c.fd, &sr, &slen, NULL, NULL);
		}
	}
	/* Wait until server has processed all 10,000 oneway calls. */
	struct ow_stat_reply sr = { 0, 0 };
	for (int retry = 0; retry < 500; retry++) {
		struct binder_transaction_data st_tr;
		memset(&st_tr, 0, sizeof(st_tr));
		st_tr.target.handle = svc;
		st_tr.code = CODE_OW_STAT;
		size_t slen = sizeof(sr);
		if (b_send_txn(c.fd, BC_TRANSACTION, &st_tr) == 0)
			read_reply(c.fd, &sr, &slen, NULL, NULL);
		if (sr.count >= (uint32_t)N_OW)
			break;
		usleep(2000);
	}
	B_CHECK(ow_sent == N_OW && sr.count == (uint32_t)N_OW && sr.bad_hash == 0,
		"10,000 oneway calls (sent=%d recv=%u bad_hash=%u)", ow_sent, sr.count, sr.bad_hash);
	b_lat_print("oneway_10000", &lat_ow);
	b_lat_free(&lat_ow);

	/* 4. Nested transactions A -> B -> A (100 iterations) */
	const int N_NEST = 100;
	struct b_lat lat_nest;
	b_lat_init(&lat_nest, N_NEST);
	int nest_ok = 0;
	for (int i = 0; i < N_NEST; i++) {
		struct {
			struct flat_binder_object cb;
			uint64_t token;
		} payload;
		memset(&payload, 0, sizeof(payload));
		payload.cb.hdr.type = BINDER_TYPE_BINDER;
		payload.cb.binder = 0x50000ULL;
		payload.cb.cookie = 0x60000ULL;
		payload.token = 0x1122334455667700ULL + (uint64_t)i;
		binder_size_t coff = 0;

		struct binder_transaction_data tr;
		memset(&tr, 0, sizeof(tr));
		tr.target.handle = svc;
		tr.code = CODE_NESTED;
		tr.data_size = sizeof(payload);
		tr.offsets_size = sizeof(coff);
		tr.data.ptr.buffer = (binder_uintptr_t)(uintptr_t)&payload;
		tr.data.ptr.offsets = (binder_uintptr_t)(uintptr_t)&coff;

		uint64_t res = 0;
		size_t rlen = sizeof(res);
		uint64_t t0 = b_now_ns();
		int r = b_send_txn(c.fd, BC_TRANSACTION, &tr);
		if (r == 0)
			r = read_reply(c.fd, &res, &rlen, NULL, NULL);
		b_lat_add(&lat_nest, b_now_ns() - t0);
		if (r == 0 && rlen == sizeof(res) && res == (payload.token ^ 0x5a5a5a5a5a5a5a5aULL))
			nest_ok++;
	}
	B_CHECK(nest_ok == N_NEST, "nested A->B->A calls (%d/%d ok)", nest_ok, N_NEST);
	b_lat_print("nested_ABA_100", &lat_nest);
	b_lat_free(&lat_nest);

	/* Stop server and context manager cleanly */
	struct binder_transaction_data stop;
	memset(&stop, 0, sizeof(stop));
	stop.target.handle = svc;
	stop.code = CODE_STOP;
	uint32_t ok = 0;
	size_t olen = sizeof(ok);
	b_send_txn(c.fd, BC_TRANSACTION, &stop);
	read_reply(c.fd, &ok, &olen, NULL, NULL);

	stop.target.handle = 0;
	b_send_txn(c.fd, BC_TRANSACTION, &stop);
	read_reply(c.fd, &ok, &olen, NULL, NULL);

	b_send_handle_cmd(c.fd, BC_RELEASE, svc);
	free(tx_buf);
	free(rx_buf);
	b_close(&c);
	return b_fails ? 1 : 0;
}

int main(int argc, char **argv)
{
	if (argc >= 2 && strcmp(argv[1], "--ctxmgr") == 0)
		return ctxmgr_run();
	if (argc >= 2 && strcmp(argv[1], "--server") == 0)
		return server_run();

	printf("TEST binder_ipc: multi-proc ctxmgr, 10k sync (0..500KiB), 10k oneway, nested A->B->A\n");
	fflush(stdout);
	B_CHECK(b_mount_binderfs() == 0, "mount binderfs");
	unlink(CTXMGR_READY);
	unlink(SERVER_READY);

	pid_t p_ctx = b_spawn(argv[0], "--ctxmgr", NULL, NULL);
	B_CHECK(p_ctx > 0, "spawn ctxmgr");
	pid_t p_srv = b_spawn(argv[0], "--server", NULL, NULL);
	B_CHECK(p_srv > 0, "spawn server");

	int rc = client_run();
	B_CHECK(rc == 0, "client checks");
	B_CHECK(b_wait_ok(p_srv) == 0, "server exited cleanly");
	B_CHECK(b_wait_ok(p_ctx) == 0, "ctxmgr exited cleanly");

	B_REPORT("binder_ipc");
	return b_fails ? 1 : 0;
}
