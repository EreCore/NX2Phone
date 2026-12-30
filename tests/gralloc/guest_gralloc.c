/* SPDX-License-Identifier: GPL-2.0-or-later
 * End-to-end guest test for guest/gralloc/core on /dev/nx2gfx in the simulator.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../../common/nx2p_gfx.h"
#include "../../guest/gralloc/core/nx2_gralloc.h"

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

static int send_handle(int sock, const struct nx2g_native_handle *h)
{
	int fds[2] = { h->data[0], h->data[1] };
	const struct nx2g_handle_ints *in = nx2g_handle_cints(h);
	char cbuf[CMSG_SPACE(sizeof(fds))];
	memset(cbuf, 0, sizeof(cbuf));
	struct iovec iov = { (void *)in, sizeof(*in) };
	struct msghdr msg = {
		.msg_iov = &iov,
		.msg_iovlen = 1,
		.msg_control = cbuf,
		.msg_controllen = sizeof(cbuf),
	};
	struct cmsghdr *ch = CMSG_FIRSTHDR(&msg);
	ch->cmsg_level = SOL_SOCKET;
	ch->cmsg_type = SCM_RIGHTS;
	ch->cmsg_len = CMSG_LEN(sizeof(fds));
	memcpy(CMSG_DATA(ch), fds, sizeof(fds));
	return sendmsg(sock, &msg, 0) == (ssize_t)sizeof(*in) ? 0 : -1;
}

static struct nx2g_native_handle *recv_handle(int sock)
{
	size_t bytes = sizeof(struct nx2g_native_handle) +
		       (NX2G_HANDLE_NUM_FDS + NX2G_HANDLE_NUM_INTS) * sizeof(int);
	struct nx2g_native_handle *h = calloc(1, bytes);
	if (!h)
		return NULL;
	h->version = (int)sizeof(struct nx2g_native_handle);
	h->num_fds = NX2G_HANDLE_NUM_FDS;
	h->num_ints = NX2G_HANDLE_NUM_INTS;
	h->data[0] = -1;
	h->data[1] = -1;

	char cbuf[CMSG_SPACE(sizeof(int) * 2)];
	struct iovec iov = { nx2g_handle_ints_mut(h), sizeof(struct nx2g_handle_ints) };
	struct msghdr msg = {
		.msg_iov = &iov,
		.msg_iovlen = 1,
		.msg_control = cbuf,
		.msg_controllen = sizeof(cbuf),
	};
	if (recvmsg(sock, &msg, MSG_CMSG_CLOEXEC) != (ssize_t)sizeof(struct nx2g_handle_ints)) {
		free(h);
		return NULL;
	}
	struct cmsghdr *ch = CMSG_FIRSTHDR(&msg);
	if (!ch || ch->cmsg_level != SOL_SOCKET || ch->cmsg_type != SCM_RIGHTS) {
		free(h);
		return NULL;
	}
	int fds[2] = { -1, -1 };
	memcpy(fds, CMSG_DATA(ch), sizeof(fds));
	h->data[0] = fds[0];
	h->data[1] = fds[1];
	return h;
}

static uint32_t read_u32(const uint8_t *p)
{
	uint32_t v;
	memcpy(&v, p, 4);
	return v;
}

static size_t write_std_hdr(uint8_t *out, int64_t std_type)
{
	const char *s = "android.hardware.graphics.common.StandardMetadataType";
	int64_t len = (int64_t)strlen(s);
	memcpy(out, &len, 8);
	memcpy(out + 8, s, (size_t)len);
	memcpy(out + 8 + len, &std_type, 8);
	return (size_t)(8 + len + 8);
}

struct dump_count {
	int begin_calls;
	int meta_calls;
};

static void on_begin_dump(void *ctx)
{
	((struct dump_count *)ctx)->begin_calls++;
}

static void on_dump_meta(void *ctx, struct nx2g_meta_type type, const void *val, size_t sz)
{
	(void)type;
	(void)val;
	(void)sz;
	((struct dump_count *)ctx)->meta_calls++;
}

/* ---- Child process for cross-process metadata + reserved region + pixel check ---- */

static int ipc_child(char **argv)
{
	int sock = atoi(argv[0]);
	int go = atoi(argv[1]);
	char c = 0;
	if (read(go, &c, 1) != 1 || c != 1)
		return 10;

	struct nx2g_native_handle *raw = recv_handle(sock);
	if (!raw)
		return 11;

	const struct nx2g_native_handle *imp = NULL;
	if (nx2g_import(raw, &imp) != NX2G_OK || !imp) {
		nx2g_raw_handle_free(raw);
		return 12;
	}
	nx2g_raw_handle_free(raw);

	/* Verify pixels */
	void *data = NULL;
	struct nx2g_rect whole = { 0, 0, 0, 0 };
	if (nx2g_lock(imp, NX2G_USAGE_CPU_READ_OFTEN, whole, -1, &data) != NX2G_OK || !data)
		return 13;
	const uint32_t *px = (const uint32_t *)data;
	if (px[0] != 0xdeadbeefU || px[1] != 0xcafebabeU)
		return 14;
	int rf = -1;
	if (nx2g_unlock(imp, &rf) != NX2G_OK)
		return 15;

	/* Verify shared metadata propagated across processes */
	uint8_t buf[512];
	const size_t hdr = 8U + strlen("android.hardware.graphics.common.StandardMetadataType") + 8U;
	int32_t n = nx2g_get_standard_metadata(imp, NX2G_META_DATASPACE, buf, sizeof(buf));
	int32_t p3 = (10 << 16) | (2 << 22) | (1 << 27);
	if (n != (int32_t)(hdr + 4) || (int32_t)read_u32(buf + hdr) != p3)
		return 16;

	n = nx2g_get_standard_metadata(imp, NX2G_META_BLEND_MODE, buf, sizeof(buf));
	if (n != (int32_t)(hdr + 4) || (int32_t)read_u32(buf + hdr) != NX2G_BLEND_COVERAGE)
		return 17;

	n = nx2g_get_standard_metadata(imp, NX2G_META_SMPTE2086, buf, sizeof(buf));
	if (n != (int32_t)(hdr + 40))
		return 18;

	n = nx2g_get_standard_metadata(imp, NX2G_META_CTA861_3, buf, sizeof(buf));
	if (n != (int32_t)(hdr + 8))
		return 19;

	/* Verify reserved region contents */
	void *res = NULL;
	uint64_t res_sz = 0;
	if (nx2g_get_reserved_region(imp, &res, &res_sz) != NX2G_OK || !res || res_sz != 256)
		return 20;
	if (memcmp(res, "NX2-RESERVED-OK", 15) != 0)
		return 21;

	/* Verify dumpBuffer + dumpAllBuffers */
	struct dump_count dc = { 0, 0 };
	if (nx2g_dump_buffer(imp, on_dump_meta, &dc) != NX2G_OK || dc.meta_calls != 21)
		return 22;
	dc.begin_calls = 0;
	dc.meta_calls = 0;
	if (nx2g_dump_all_buffers(on_begin_dump, on_dump_meta, &dc) != NX2G_OK ||
	    dc.begin_calls != 1 || dc.meta_calls != 21)
		return 23;

	if (nx2g_free(imp) != NX2G_OK)
		return 24;

	close(sock);
	close(go);
	return 0;
}

static void test_all_formats_e2e(void)
{
	const uint32_t fmts[] = {
		NX2P_FMT_RGBA_8888, NX2P_FMT_RGBX_8888, NX2P_FMT_RGB_565, NX2P_FMT_BGRA_8888,
		NX2P_FMT_RGBA_FP16, NX2P_FMT_BLOB, NX2P_FMT_IMPLEMENTATION, NX2P_FMT_YCBCR_420_888,
		NX2P_FMT_RGBA_1010102, NX2P_FMT_R_8, NX2P_FMT_YV12,
	};
	int all_ok = 1;

	for (size_t i = 0; i < sizeof(fmts) / sizeof(fmts[0]); i++) {
		struct nx2g_desc d;
		memset(&d, 0, sizeof(d));
		snprintf(d.name, sizeof(d.name), "fmt_%#x", fmts[i]);
		d.width = (fmts[i] == NX2P_FMT_BLOB) ? 1024 : 64;
		d.height = (fmts[i] == NX2P_FMT_BLOB) ? 1 : 64;
		d.layers = 1;
		d.format = fmts[i];
		d.usage = NX2G_USAGE_CPU_READ_OFTEN | NX2G_USAGE_CPU_WRITE_OFTEN;

		struct nx2g_native_handle *raw = NULL;
		uint32_t stride = 0;
		const struct nx2g_native_handle *imp = NULL;
		if (nx2g_alloc(&d, 1, &raw, &stride) != NX2G_OK || !raw || stride < (uint32_t)d.width) {
			all_ok = 0;
			continue;
		}
		if (nx2g_import(raw, &imp) != NX2G_OK || !imp) {
			nx2g_raw_handle_free(raw);
			all_ok = 0;
			continue;
		}
		nx2g_raw_handle_free(raw);

		void *ptr = NULL;
		struct nx2g_rect r = { 0, 0, d.width, d.height };
		if (nx2g_lock(imp, NX2G_USAGE_CPU_WRITE_OFTEN, r, -1, &ptr) != NX2G_OK || !ptr) {
			all_ok = 0;
		} else {
			((uint8_t *)ptr)[0] = (uint8_t)(0xa0 + i);
			int rf = -1;
			if (nx2g_unlock(imp, &rf) != NX2G_OK)
				all_ok = 0;
			if (nx2g_lock(imp, NX2G_USAGE_CPU_READ_OFTEN, r, rf, &ptr) != NX2G_OK ||
			    ((uint8_t *)ptr)[0] != (uint8_t)(0xa0 + i))
				all_ok = 0;
			if (nx2g_unlock(imp, &rf) != NX2G_OK)
				all_ok = 0;
		}

		/* Check PIXEL_FORMAT_REQUESTED and PLANE_LAYOUTS + CROP */
		uint8_t mbuf[1024];
		const size_t mhdr = 8U + strlen("android.hardware.graphics.common.StandardMetadataType") + 8U;
		int32_t n = nx2g_get_standard_metadata(imp, NX2G_META_PIXEL_FORMAT_REQUESTED, mbuf, sizeof(mbuf));
		if (n != (int32_t)(mhdr + 4U) || read_u32(mbuf + mhdr) != fmts[i])
			all_ok = 0;
		if (nx2g_get_standard_metadata(imp, NX2G_META_PLANE_LAYOUTS, mbuf, sizeof(mbuf)) <= (int32_t)mhdr)
			all_ok = 0;
		if (nx2g_get_standard_metadata(imp, NX2G_META_CROP, mbuf, sizeof(mbuf)) <= (int32_t)mhdr)
			all_ok = 0;
		if (nx2g_get_standard_metadata(imp, NX2G_META_STRIDE, mbuf, sizeof(mbuf)) != (int32_t)(mhdr + 4U) ||
		    read_u32(mbuf + mhdr) != stride)
			all_ok = 0;

		if (nx2g_free(imp) != NX2G_OK)
			all_ok = 0;
	}
	T(all_ok, "gralloc: all 11 formats alloc/import/lock/metadata/free");
}

static void test_strict_import_and_locks(void)
{
	struct nx2g_desc d;
	memset(&d, 0, sizeof(d));
	snprintf(d.name, sizeof(d.name), "strict_test");
	d.width = 64;
	d.height = 64;
	d.layers = 1;
	d.format = NX2P_FMT_RGBA_8888;
	d.usage = NX2G_USAGE_CPU_READ_OFTEN | NX2G_USAGE_CPU_WRITE_OFTEN;

	struct nx2g_native_handle *raw = NULL;
	uint32_t stride = 0;
	T(nx2g_alloc(&d, 1, &raw, &stride) == NX2G_OK && raw != NULL, "strict: alloc");

	/* Un-imported raw handle must be rejected by free/lock/unlock/metadata. */
	T(nx2g_free(raw) == NX2G_ERR_BAD_BUFFER, "strict: free(raw) -> BAD_BUFFER");
	int rf = -1;
	T(nx2g_unlock(raw, &rf) == NX2G_ERR_BAD_BUFFER, "strict: unlock(raw) -> BAD_BUFFER");

	/* Forged checksum / tampered int / swapped fds / pipe fd must all fail import safely. */
	const struct nx2g_native_handle *bad_imp = NULL;
	struct nx2g_handle_ints *in = nx2g_handle_ints_mut(raw);
	in->width ^= 1U;
	T(nx2g_import(raw, &bad_imp) == NX2G_ERR_BAD_BUFFER, "strict: bit-flipped width -> BAD_BUFFER");
	in->checksum = nx2g_handle_checksum(in); /* even with valid checksum, kernel NX2P_BUF_INFO rejects! */
	T(nx2g_import(raw, &bad_imp) == NX2G_ERR_BAD_BUFFER,
	  "strict: recomputed checksum mismatching kernel -> BAD_BUFFER");
	in->width ^= 1U;
	in->checksum = nx2g_handle_checksum(in);

	/* Swap buf_fd and meta_fd: kernel NX2P_BUF_INFO on memfd must reject! */
	int tmp = raw->data[0];
	raw->data[0] = raw->data[1];
	raw->data[1] = tmp;
	T(nx2g_import(raw, &bad_imp) == NX2G_ERR_BAD_BUFFER, "strict: swapped buf/meta fds -> BAD_BUFFER");
	raw->data[1] = raw->data[0];
	raw->data[0] = tmp;

	/* Two independent imports + re-import of already-imported handle. */
	const struct nx2g_native_handle *imp1 = NULL, *imp2 = NULL, *imp3 = NULL;
	T(nx2g_import(raw, &imp1) == NX2G_OK && nx2g_import(raw, &imp2) == NX2G_OK && imp1 != imp2,
	  "strict: two distinct imports from same raw handle");
	T(nx2g_import(imp1, &imp3) == NX2G_OK && imp3 != imp1, "strict: re-import already imported handle");

	uint32_t tfds = 0, tints = 0;
	T(nx2g_get_transport_size(imp1, &tfds, &tints) == NX2G_OK && tfds == 2 && tints == 24,
	  "strict: getTransportSize -> (2, 24)");

	/* Nested lock/unlock + flushLockedBuffer + rereadLockedBuffer + fence ownership. */
	void *p1 = NULL, *p2 = NULL;
	struct nx2g_rect r = { 0, 0, 64, 64 };
	struct nx2g_rect bad_r = { 0, 0, 128, 128 };
	T(nx2g_lock(imp1, 0, r, -1, &p1) == NX2G_ERR_BAD_VALUE, "lock: cpuUsage=0 -> BAD_VALUE");
	T(nx2g_lock(imp1, NX2G_USAGE_GPU_TEXTURE, r, -1, &p1) == NX2G_ERR_BAD_VALUE,
	  "lock: non-CPU usage -> BAD_VALUE");
	T(nx2g_lock(imp1, NX2G_USAGE_CPU_WRITE_OFTEN, bad_r, -1, &p1) == NX2G_ERR_BAD_VALUE,
	  "lock: out-of-bounds region -> BAD_VALUE");
	T(nx2g_flush_locked(imp1) == NX2G_ERR_BAD_BUFFER, "flush on unlocked -> BAD_BUFFER");
	T(nx2g_reread_locked(imp1) == NX2G_ERR_BAD_BUFFER, "reread on unlocked -> BAD_BUFFER");

	/* Lock with real signaled sw_sync fence, verify fence fd is closed by lock! */
	int tl = open("/dev/sw_sync", O_RDWR | O_CLOEXEC);
	struct sw_sync_create_fence_data fd1 = { .value = 1, .name = "g_lock", .fence = -1 };
	uint32_t inc = 1;
	T(tl >= 0 && ioctl(tl, SW_SYNC_IOC_CREATE_FENCE, &fd1) == 0 && ioctl(tl, SW_SYNC_IOC_INC, &inc) == 0,
	  "lock: created signaled sw_sync fence");
	int fence_fd = fd1.fence;
	T(nx2g_lock(imp1, NX2G_USAGE_CPU_WRITE_OFTEN, r, fence_fd, &p1) == NX2G_OK && p1 != NULL,
	  "lock: with signaled fence succeeded");
	T(fcntl(fence_fd, F_GETFD) == -1 && errno == EBADF, "lock: closed acquireFence fd");

	/* Nested lock on imp1 + concurrent read lock on imp2 + flush/reread. */
	T(nx2g_lock(imp1, NX2G_USAGE_CPU_WRITE_OFTEN, r, -1, &p2) == NX2G_OK && p2 == p1,
	  "lock: nested second lock succeeded");
	void *rp = NULL;
	T(nx2g_lock(imp2, NX2G_USAGE_CPU_READ_OFTEN, r, -1, &rp) == NX2G_OK && rp == p1,
	  "lock: second import read lock sees same shared buffer");
	((uint32_t *)p1)[0] = 0x11223344U;
	T(nx2g_flush_locked(imp1) == NX2G_OK && nx2g_reread_locked(imp2) == NX2G_OK,
	  "lock: flushLockedBuffer + rereadLockedBuffer");
	T(((uint32_t *)rp)[0] == 0x11223344U, "lock: flushed pixel visible after reread");

	T(nx2g_unlock(imp2, &rf) == NX2G_OK, "unlock: imp2");
	T(nx2g_unlock(imp1, &rf) == NX2G_OK, "unlock: imp1 (nested 1/2)");
	T(nx2g_unlock(imp1, &rf) == NX2G_OK, "unlock: imp1 (nested 2/2)");
	T(nx2g_unlock(imp1, &rf) == NX2G_ERR_BAD_BUFFER, "unlock: 3rd unmatched -> BAD_BUFFER");

	T(nx2g_free(imp1) == NX2G_OK && nx2g_free(imp2) == NX2G_OK && nx2g_free(imp3) == NX2G_OK,
	  "strict: free all 3 imports");
	nx2g_raw_handle_free(raw);
	if (tl >= 0)
		close(tl);
}

static void test_cross_process_gralloc(void)
{
	int sp[2], go[2];
	T(socketpair(AF_UNIX, SOCK_STREAM, 0, sp) == 0 && pipe(go) == 0, "xproc: socket + pipe");

	struct nx2g_desc d;
	memset(&d, 0, sizeof(d));
	snprintf(d.name, sizeof(d.name), "SharedSurface");
	d.width = 64;
	d.height = 64;
	d.layers = 1;
	d.format = NX2P_FMT_RGBA_8888;
	d.usage = NX2G_USAGE_CPU_READ_OFTEN | NX2G_USAGE_CPU_WRITE_OFTEN | NX2G_USAGE_GPU_TEXTURE;
	d.reserved_size = 256;

	struct nx2g_native_handle *raw = NULL;
	uint32_t stride = 0;
	const struct nx2g_native_handle *imp = NULL;
	T(nx2g_alloc(&d, 1, &raw, &stride) == NX2G_OK && nx2g_import(raw, &imp) == NX2G_OK,
	  "xproc: alloc + import with reserved_size=256");

	/* Write pixels */
	void *data = NULL;
	struct nx2g_rect r = { 0, 0, 64, 64 };
	T(nx2g_lock(imp, NX2G_USAGE_CPU_WRITE_OFTEN, r, -1, &data) == NX2G_OK, "xproc: lock write");
	((uint32_t *)data)[0] = 0xdeadbeefU;
	((uint32_t *)data)[1] = 0xcafebabeU;
	int rf = -1;
	T(nx2g_unlock(imp, &rf) == NX2G_OK, "xproc: unlock");

	/* Set shared metadata: DATASPACE, BLEND_MODE, SMPTE2086, CTA861_3 */
	uint8_t mb[128];
	size_t hdr = write_std_hdr(mb, NX2G_META_DATASPACE);
	int32_t p3 = (10 << 16) | (2 << 22) | (1 << 27);
	memcpy(mb + hdr, &p3, 4);
	T(nx2g_set_standard_metadata(imp, NX2G_META_DATASPACE, mb, hdr + 4) == NX2G_OK, "xproc: set DATASPACE");

	hdr = write_std_hdr(mb, NX2G_META_BLEND_MODE);
	int32_t bm = NX2G_BLEND_COVERAGE;
	memcpy(mb + hdr, &bm, 4);
	T(nx2g_set_standard_metadata(imp, NX2G_META_BLEND_MODE, mb, hdr + 4) == NX2G_OK, "xproc: set BLEND_MODE");

	hdr = write_std_hdr(mb, NX2G_META_SMPTE2086);
	float s2086[10] = { 0.68f, 0.32f, 0.265f, 0.69f, 0.15f, 0.06f, 0.3127f, 0.329f, 1000.0f, 0.001f };
	memcpy(mb + hdr, s2086, sizeof(s2086));
	T(nx2g_set_standard_metadata(imp, NX2G_META_SMPTE2086, mb, hdr + sizeof(s2086)) == NX2G_OK,
	  "xproc: set SMPTE2086");

	hdr = write_std_hdr(mb, NX2G_META_CTA861_3);
	float cta[2] = { 800.0f, 120.0f };
	memcpy(mb + hdr, cta, sizeof(cta));
	T(nx2g_set_standard_metadata(imp, NX2G_META_CTA861_3, mb, hdr + sizeof(cta)) == NX2G_OK,
	  "xproc: set CTA861_3");

	/* Write into reserved region */
	void *res = NULL;
	uint64_t res_sz = 0;
	T(nx2g_get_reserved_region(imp, &res, &res_sz) == NX2G_OK && res != NULL && res_sz == 256,
	  "xproc: getReservedRegion -> 256B");
	memcpy(res, "NX2-RESERVED-OK", 15);

	/* Spawn child and send handle via SCM_RIGHTS, then drop parent's copies before child runs! */
	pid_t pid = fork();
	if (pid == 0) {
		close(sp[0]);
		close(go[1]);
		char a0[16], a1[16];
		snprintf(a0, sizeof(a0), "%d", sp[1]);
		snprintf(a1, sizeof(a1), "%d", go[0]);
		execl("/proc/self/exe", "gralloc_test", "xproc_child", a0, a1, NULL);
		_exit(99);
	}
	close(sp[1]);
	close(go[0]);

	T(send_handle(sp[0], raw) == 0, "xproc: send native_handle over Unix socket");
	T(nx2g_free(imp) == NX2G_OK, "xproc: parent freed imported handle");
	nx2g_raw_handle_free(raw);
	T(write(go[1], "\1", 1) == 1, "xproc: wake child after parent closed everything");
	close(sp[0]);
	close(go[1]);

	int st = -1;
	T(waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0,
	  "xproc: child verified pixels, 21 metadata, reserved region, dump (status=%#x)", st);
}

int main(int argc, char **argv)
{
	if (argc == 4 && !strcmp(argv[1], "xproc_child"))
		return ipc_child(argv + 2);

	test_all_formats_e2e();
	test_strict_import_and_locks();
	test_cross_process_gralloc();

	printf("GRALLOC-GUEST-%s (%d failures)\n", g_bad ? "FAIL" : "OK", g_bad);
	return g_bad != 0;
}
