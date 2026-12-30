/* SPDX-License-Identifier: GPL-2.0-or-later
 * Host unit tests for guest/gralloc/core (formats, handle validation, metadata wire ABI).
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../common/nx2p_gfx.h"
#include "../../guest/gralloc/core/nx2_gralloc.h"

static int g_fail;

#define CHECK(cond, ...) \
	do { \
		if (!(cond)) { \
			g_fail++; \
			fprintf(stderr, "FAIL [%s:%d]: ", __FILE__, __LINE__); \
			fprintf(stderr, __VA_ARGS__); \
			fprintf(stderr, "\n"); \
		} \
	} while (0)

static struct nx2g_desc make_desc(int32_t w, int32_t h, uint32_t fmt, uint64_t usage)
{
	struct nx2g_desc d;
	memset(&d, 0, sizeof(d));
	snprintf(d.name, sizeof(d.name), "unit_buf");
	d.width = w;
	d.height = h;
	d.layers = 1;
	d.format = fmt;
	d.usage = usage;
	return d;
}

static void test_formats_and_usages(void)
{
	uint32_t resolved = 0;
	const uint64_t cpu_rw = NX2G_USAGE_CPU_READ_OFTEN | NX2G_USAGE_CPU_WRITE_OFTEN;
	const uint64_t gpu_rt = NX2G_USAGE_GPU_TEXTURE | NX2G_USAGE_GPU_RENDER_TARGET;

	/* All 11 formats of common/nx2p_gfx.h must be accepted with compatible usage. */
	const uint32_t ok_2d[] = {
		NX2P_FMT_RGBA_8888, NX2P_FMT_RGBX_8888, NX2P_FMT_RGB_565,
		NX2P_FMT_BGRA_8888, NX2P_FMT_RGBA_FP16, NX2P_FMT_IMPLEMENTATION,
		NX2P_FMT_RGBA_1010102, NX2P_FMT_R_8,
	};
	for (size_t i = 0; i < sizeof(ok_2d) / sizeof(ok_2d[0]); i++) {
		struct nx2g_desc d = make_desc(64, 64, ok_2d[i], cpu_rw | NX2G_USAGE_GPU_TEXTURE);
		CHECK(nx2g_validate_desc(&d, &resolved) == NX2G_OK, "format %#x rejected", ok_2d[i]);
		if (ok_2d[i] == NX2P_FMT_IMPLEMENTATION)
			CHECK(resolved == NX2P_FMT_RGBA_8888, "IMPLEMENTATION did not resolve to RGBA_8888");
		else
			CHECK(resolved == ok_2d[i], "resolved mismatch for %#x", ok_2d[i]);
		CHECK(nx2g_format_fourcc(resolved) != 0, "missing fourcc for %#x", resolved);
	}

	/* BLOB: height must be 1, never texture/composer. */
	struct nx2g_desc blob = make_desc(4096, 1, NX2P_FMT_BLOB, cpu_rw | NX2G_USAGE_GPU_DATA_BUFFER);
	CHECK(nx2g_is_supported(&blob), "valid BLOB rejected");
	blob.height = 2;
	CHECK(!nx2g_is_supported(&blob), "BLOB height=2 accepted");
	blob.height = 1;
	blob.usage = cpu_rw | NX2G_USAGE_GPU_TEXTURE;
	CHECK(!nx2g_is_supported(&blob), "BLOB GPU_TEXTURE accepted");

	/* YUV 4:2:0: valid for CPU/VIDEO/TEXTURE/OVERLAY, rejected for GPU_RENDER_TARGET. */
	struct nx2g_desc nv12 = make_desc(128, 72, NX2P_FMT_YCBCR_420_888,
					  cpu_rw | NX2G_USAGE_VIDEO_DECODER | NX2G_USAGE_GPU_TEXTURE);
	CHECK(nx2g_is_supported(&nv12), "valid NV12 rejected");
	nv12.usage |= NX2G_USAGE_GPU_RENDER_TARGET;
	CHECK(!nx2g_is_supported(&nv12), "NV12 GPU_RENDER_TARGET accepted");

	struct nx2g_desc yv12 = make_desc(64, 64, NX2P_FMT_YV12, cpu_rw | NX2G_USAGE_VIDEO_DECODER);
	CHECK(nx2g_is_supported(&yv12), "valid YV12 rejected");
	yv12.width = 63;
	CHECK(!nx2g_is_supported(&yv12), "odd YV12 width accepted");

	/* FRONT_BUFFER + COMPOSER + GPU combinations (SurfaceFlinger / HWUI). */
	struct nx2g_desc fb = make_desc(1280, 720, NX2P_FMT_RGBA_8888,
					gpu_rt | NX2G_USAGE_COMPOSER_OVERLAY |
					NX2G_USAGE_COMPOSER_CLIENT_TARGET | NX2G_USAGE_FRONT_BUFFER);
	CHECK(nx2g_is_supported(&fb), "FRONT_BUFFER RGBA_8888 rejected");

	/* Rejected formats (not in common/nx2p_gfx.h or camera/depth). */
	const uint32_t bad_fmts[] = { 0, 3 /* RGB_888 */, 0x20 /* RAW16 */, 0x25 /* RAW10 */,
				      0x30 /* DEPTH_16 */, 0x36 /* P010 */, 0x3b /* RGBA_10101010 */ };
	for (size_t i = 0; i < sizeof(bad_fmts) / sizeof(bad_fmts[0]); i++) {
		struct nx2g_desc d = make_desc(64, 64, bad_fmts[i], cpu_rw);
		CHECK(!nx2g_is_supported(&d), "unsupported format %#x accepted", bad_fmts[i]);
	}

	/* Rejected usages: PROTECTED, CAMERA, RENDERSCRIPT, SENSOR, CUBE_MAP, NPU, unknown/vendor bits. */
	const uint64_t bad_usages[] = {
		NX2G_USAGE_PROTECTED,
		NX2G_USAGE_CAMERA_OUTPUT,
		NX2G_USAGE_CAMERA_INPUT,
		NX2G_USAGE_RENDERSCRIPT,
		NX2G_USAGE_SENSOR_DIRECT_DATA,
		NX2G_USAGE_GPU_CUBE_MAP,
		NX2G_USAGE_GPU_MIPMAP_COMPLETE,
		NX2G_USAGE_HW_IMAGE_ENCODER,
		NX2G_USAGE_NPU,
		1ULL << 10,
		1ULL << 13,
		1ULL << 34,
		1ULL << 28,
		1ULL << 48,
		1ULL, /* invalid CPU_READ enum value */
		1ULL << 4, /* invalid CPU_WRITE enum value */
	};
	for (size_t i = 0; i < sizeof(bad_usages) / sizeof(bad_usages[0]); i++) {
		struct nx2g_desc d = make_desc(64, 64, NX2P_FMT_RGBA_8888, bad_usages[i]);
		CHECK(!nx2g_is_supported(&d), "disallowed usage %#llx accepted",
		      (unsigned long long)bad_usages[i]);
	}

	/* layerCount=0, layerCount=2, unknown additionalOptions, negative reserved_size. */
	struct nx2g_desc d = make_desc(64, 64, NX2P_FMT_RGBA_8888, cpu_rw);
	d.layers = 0;
	CHECK(nx2g_validate_desc(&d, NULL) == NX2G_ERR_BAD_DESCRIPTOR, "layers=0 wrong error");
	d.layers = 2;
	CHECK(nx2g_validate_desc(&d, NULL) == NX2G_ERR_UNSUPPORTED, "layers=2 wrong error");
	d.layers = 1;
	d.extra_option_count = 1;
	CHECK(nx2g_validate_desc(&d, NULL) == NX2G_ERR_UNSUPPORTED, "extra options accepted");
	d.extra_option_count = 0;
	d.reserved_size = -1;
	CHECK(nx2g_validate_desc(&d, NULL) == NX2G_ERR_BAD_DESCRIPTOR, "negative reserved_size accepted");
}

static void test_handle_validation(void)
{
	uint8_t storage[sizeof(struct nx2g_native_handle) + (NX2G_HANDLE_NUM_FDS + NX2G_HANDLE_NUM_INTS) * sizeof(int)];
	struct nx2g_native_handle *h = (struct nx2g_native_handle *)storage;
	memset(storage, 0, sizeof(storage));
	h->version = (int)sizeof(struct nx2g_native_handle);
	h->num_fds = NX2G_HANDLE_NUM_FDS;
	h->num_ints = NX2G_HANDLE_NUM_INTS;
	h->data[0] = 3;
	h->data[1] = 4;

	struct nx2g_handle_ints *in = nx2g_handle_ints_mut(h);
	in->magic = NX2G_HANDLE_MAGIC;
	in->abi_version = NX2G_HANDLE_ABI_VERSION;
	nx2g_u64_to_parts(77ULL, &in->id_lo, &in->id_hi);
	nx2g_u64_to_parts(64ULL * 64ULL * 4ULL, &in->size_lo, &in->size_hi);
	in->width = 64;
	in->height = 64;
	in->layers = 1;
	in->stride = 64;
	in->format_requested = NX2P_FMT_IMPLEMENTATION;
	in->format_resolved = NX2P_FMT_RGBA_8888;
	nx2g_u64_to_parts(NX2G_USAGE_CPU_READ_OFTEN | NX2G_USAGE_CPU_WRITE_OFTEN, &in->usage_lo, &in->usage_hi);
	in->meta_size = 4096;
	nx2g_u64_to_parts(128ULL, &in->reserved_size_lo, &in->reserved_size_hi);
	in->checksum = nx2g_handle_checksum(in);

	CHECK(nx2g_validate_handle_struct(h) == NX2G_OK, "valid handle failed validation");
	CHECK(nx2g_validate_handle_struct(NULL) == NX2G_ERR_BAD_BUFFER, "NULL handle accepted");

	/* Flip a bit in EVERY single word of nx2g_handle_ints and ensure checksum/validation rejects it. */
	uint32_t *words = (uint32_t *)in;
	for (size_t i = 0; i < NX2G_HANDLE_NUM_INTS; i++) {
		words[i] ^= 1U;
		CHECK(nx2g_validate_handle_struct(h) == NX2G_ERR_BAD_BUFFER,
		      "bit flip in handle word %zu was not detected", i);
		words[i] ^= 1U;
	}

	/* Bad header fields and bad fds. */
	h->version = 8;
	CHECK(nx2g_validate_handle_struct(h) == NX2G_ERR_BAD_BUFFER, "bad version accepted");
	h->version = 12;
	h->num_fds = 1;
	CHECK(nx2g_validate_handle_struct(h) == NX2G_ERR_BAD_BUFFER, "bad num_fds accepted");
	h->num_fds = 2;
	h->data[1] = h->data[0];
	CHECK(nx2g_validate_handle_struct(h) == NX2G_ERR_BAD_BUFFER, "duplicate fds accepted");
	h->data[1] = -1;
	CHECK(nx2g_validate_handle_struct(h) == NX2G_ERR_BAD_BUFFER, "negative meta_fd accepted");
	h->data[1] = 4;

	/* Even with recomputed checksum, forged inconsistent fields must fail. */
	in->format_resolved = NX2P_FMT_RGB_565;
	in->checksum = nx2g_handle_checksum(in);
	CHECK(nx2g_validate_handle_struct(h) == NX2G_ERR_BAD_BUFFER, "mismatched resolved format accepted");
	in->format_resolved = NX2P_FMT_RGBA_8888;
	in->size_lo = 16; /* too small for 64x64x4 */
	in->checksum = nx2g_handle_checksum(in);
	CHECK(nx2g_validate_handle_struct(h) == NX2G_ERR_BAD_BUFFER, "undersized buffer accepted");
}

static uint64_t read_u64(const uint8_t *p)
{
	uint64_t v;
	memcpy(&v, p, 8);
	return v;
}

static uint32_t read_u32(const uint8_t *p)
{
	uint32_t v;
	memcpy(&v, p, 4);
	return v;
}

static void test_metadata_wire_format(void)
{
	struct nx2g_handle_ints in;
	struct nx2g_shared_meta meta;
	uint8_t buf[1024];

	memset(&in, 0, sizeof(in));
	memset(&meta, 0, sizeof(meta));
	in.magic = NX2G_HANDLE_MAGIC;
	in.abi_version = NX2G_HANDLE_ABI_VERSION;
	nx2g_u64_to_parts(0x123456789abcdef0ULL, &in.id_lo, &in.id_hi);
	nx2g_u64_to_parts(64ULL * 128ULL * 4ULL, &in.size_lo, &in.size_hi);
	in.width = 64;
	in.height = 128;
	in.layers = 1;
	in.stride = 64;
	in.format_requested = NX2P_FMT_RGBA_8888;
	in.format_resolved = NX2P_FMT_RGBA_8888;
	nx2g_u64_to_parts(NX2G_USAGE_CPU_READ_OFTEN | NX2G_USAGE_CPU_WRITE_OFTEN, &in.usage_lo, &in.usage_hi);

	meta.magic = NX2G_META_MAGIC;
	meta.version = NX2G_META_VERSION;
	meta.buffer_id = 0x123456789abcdef0ULL;
	snprintf(meta.name, sizeof(meta.name), "Hello, World!");

	const size_t name_len = strlen("android.hardware.graphics.common.StandardMetadataType");
	const size_t hdr_len = 8U + name_len + 8U;
	CHECK(hdr_len == 69U, "unexpected header length %zu", hdr_len);

	/* BUFFER_ID */
	int32_t n = nx2g_encode_std_meta(&in, &meta, NX2G_META_BUFFER_ID, buf, sizeof(buf));
	CHECK(n == (int32_t)(hdr_len + 8U), "BUFFER_ID len=%d", n);
	CHECK(read_u64(buf) == name_len, "header name len mismatch");
	CHECK(read_u64(buf + 8U + name_len) == NX2G_META_BUFFER_ID, "header type mismatch");
	CHECK(read_u64(buf + hdr_len) == 0x123456789abcdef0ULL, "BUFFER_ID value mismatch");

	/* Size query with NULL dest */
	CHECK(nx2g_encode_std_meta(&in, &meta, NX2G_META_BUFFER_ID, NULL, 0) == n, "NULL query mismatch");
	CHECK(nx2g_encode_std_meta(&in, &meta, NX2G_META_BUFFER_ID, NULL, 16) == -NX2G_ERR_BAD_VALUE,
	      "NULL with nonzero size should fail");

	/* NAME */
	n = nx2g_encode_std_meta(&in, &meta, NX2G_META_NAME, buf, sizeof(buf));
	CHECK(n == (int32_t)(hdr_len + 8U + 13U), "NAME len=%d", n);
	CHECK(read_u64(buf + hdr_len) == 13U && memcmp(buf + hdr_len + 8U, "Hello, World!", 13U) == 0,
	      "NAME payload mismatch");

	/* FOURCC for RGBA_8888 must be DRM_FORMAT_ABGR8888 ('A','B','2','4'). */
	n = nx2g_encode_std_meta(&in, &meta, NX2G_META_PIXEL_FORMAT_FOURCC, buf, sizeof(buf));
	CHECK(n == (int32_t)(hdr_len + 4U), "FOURCC len=%d", n);
	CHECK(read_u32(buf + hdr_len) == 0x34324241U, "RGBA_8888 fourcc=%#x", read_u32(buf + hdr_len));

	/* STRIDE */
	n = nx2g_encode_std_meta(&in, &meta, NX2G_META_STRIDE, buf, sizeof(buf));
	CHECK(n == (int32_t)(hdr_len + 4U) && read_u32(buf + hdr_len) == 64U, "STRIDE mismatch");

	/* DATASPACE set + get roundtrip */
	int32_t p3 = (10 << 16) | (2 << 22) | (1 << 27);
	memcpy(buf + hdr_len, &p3, 4);
	uint64_t type_ds = NX2G_META_DATASPACE;
	memcpy(buf + 8U + name_len, &type_ds, 8);
	CHECK(nx2g_apply_std_meta(&meta, NX2G_META_DATASPACE, buf, hdr_len + 4U) == NX2G_OK,
	      "set DATASPACE failed");
	n = nx2g_encode_std_meta(&in, &meta, NX2G_META_DATASPACE, buf, sizeof(buf));
	CHECK(n == (int32_t)(hdr_len + 4U) && (int32_t)read_u32(buf + hdr_len) == p3,
	      "get DATASPACE mismatch");

	/* SMPTE2086 unset -> 0 bytes, set -> 67 + 40 bytes, clear -> 0 bytes */
	CHECK(nx2g_encode_std_meta(&in, &meta, NX2G_META_SMPTE2086, buf, sizeof(buf)) == 0,
	      "unset SMPTE2086 not empty");
	uint64_t type_2086 = NX2G_META_SMPTE2086;
	memcpy(buf + 8U + name_len, &type_2086, 8);
	float fvals[10] = { 0.68f, 0.32f, 0.265f, 0.69f, 0.15f, 0.06f, 0.3127f, 0.329f, 1000.0f, 0.001f };
	memcpy(buf + hdr_len, fvals, sizeof(fvals));
	CHECK(nx2g_apply_std_meta(&meta, NX2G_META_SMPTE2086, buf, hdr_len + sizeof(fvals)) == NX2G_OK,
	      "set SMPTE2086 failed");
	n = nx2g_encode_std_meta(&in, &meta, NX2G_META_SMPTE2086, buf, sizeof(buf));
	CHECK(n == (int32_t)(hdr_len + 40U) && memcmp(buf + hdr_len, fvals, sizeof(fvals)) == 0,
	      "get SMPTE2086 mismatch");
	CHECK(nx2g_apply_std_meta(&meta, NX2G_META_SMPTE2086, buf, 0) == NX2G_OK, "clear SMPTE2086 failed");
	CHECK(nx2g_encode_std_meta(&in, &meta, NX2G_META_SMPTE2086, buf, sizeof(buf)) == 0,
	      "cleared SMPTE2086 not empty");

	/* CTA861_3 unset -> 0, set -> 67 + 8, clear -> 0 */
	CHECK(nx2g_encode_std_meta(&in, &meta, NX2G_META_CTA861_3, buf, sizeof(buf)) == 0,
	      "unset CTA861_3 not empty");
	uint64_t type_cta = NX2G_META_CTA861_3;
	memcpy(buf + 8U + name_len, &type_cta, 8);
	float cta[2] = { 1000.0f, 140.0f };
	memcpy(buf + hdr_len, cta, sizeof(cta));
	CHECK(nx2g_apply_std_meta(&meta, NX2G_META_CTA861_3, buf, hdr_len + sizeof(cta)) == NX2G_OK,
	      "set CTA861_3 failed");
	n = nx2g_encode_std_meta(&in, &meta, NX2G_META_CTA861_3, buf, sizeof(buf));
	CHECK(n == (int32_t)(hdr_len + 8U) && memcmp(buf + hdr_len, cta, sizeof(cta)) == 0,
	      "get CTA861_3 mismatch");

	/* Constant fields reject set with BAD_VALUE; unknown types reject with UNSUPPORTED. */
	CHECK(nx2g_apply_std_meta(&meta, NX2G_META_WIDTH, buf, hdr_len + 8U) == NX2G_ERR_BAD_VALUE,
	      "set WIDTH did not return BAD_VALUE");
	CHECK(nx2g_apply_std_meta(&meta, NX2G_META_SMPTE2094_50, buf, hdr_len) == NX2G_ERR_UNSUPPORTED,
	      "set SMPTE2094_50 did not return UNSUPPORTED");

	/* List of supported metadata types: 21 gettable, 4 settable. */
	const struct nx2g_meta_desc *list = NULL;
	size_t count = 0, gettable = 0, settable = 0;
	CHECK(nx2g_list_supported_metadata(&list, &count) == NX2G_OK && count == 21U,
	      "expected 21 supported metadata entries, got %zu", count);
	for (size_t i = 0; i < count; i++) {
		gettable += list[i].is_gettable ? 1U : 0U;
		settable += list[i].is_settable ? 1U : 0U;
		int32_t sz = nx2g_encode_std_meta(&in, &meta, list[i].type.value, buf, sizeof(buf));
		CHECK(sz >= 0, "supported metadata %lld failed to encode (%d)",
		      (long long)list[i].type.value, sz);
	}
	CHECK(gettable == 21U && settable == 4U, "gettable=%zu settable=%zu", gettable, settable);
}

int main(void)
{
	test_formats_and_usages();
	test_handle_validation();
	test_metadata_wire_format();
	printf("GRALLOC-UNIT-%s (%d failures)\n", g_fail ? "FAIL" : "OK", g_fail);
	return g_fail != 0;
}
