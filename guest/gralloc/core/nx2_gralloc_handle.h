/* SPDX-License-Identifier: GPL-2.0-or-later
 * Wire layout of NX2Phone gralloc buffer handles and shared memfd metadata.
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * struct nx2g_native_handle has the exact binary layout of cutils'
 * native_handle_t (version = 12, numFds = 2, numInts = 24), so the C core
 * works standalone without system headers while staying ABI-identical in
 * mapper.nx2.so and the AIDL allocator service.
 */
#ifndef NX2_GRALLOC_HANDLE_H
#define NX2_GRALLOC_HANDLE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NX2G_HANDLE_MAGIC       0x4E583247U /* "NX2G" */
#define NX2G_HANDLE_ABI_VERSION 1U
#define NX2G_HANDLE_NUM_FDS     2
#define NX2G_HANDLE_NUM_INTS    24

#define NX2G_META_MAGIC         0x4E584D54U /* "NXMT" */
#define NX2G_META_VERSION       1U
#define NX2G_NAME_MAX           128U
#define NX2G_MAX_RESERVED_SIZE  (16ULL << 20)
#define NX2G_MAX_META_SIZE      (NX2G_MAX_RESERVED_SIZE + 65536ULL)

/* Matches cutils/native_handle.h byte-for-byte. */
struct nx2g_native_handle {
	int version;    /* sizeof(struct nx2g_native_handle) == 12 */
	int num_fds;
	int num_ints;
	int data[];     /* data[0..num_fds-1] = fds, then ints */
};

#ifdef __cplusplus
#define NX2G_STATIC_ASSERT(cond, msg) static_assert(cond, msg)
#else
#define NX2G_STATIC_ASSERT(cond, msg) _Static_assert(cond, msg)
#endif

NX2G_STATIC_ASSERT(sizeof(struct nx2g_native_handle) == 12, "native_handle_t header size");

/* Immutable buffer attributes carried in data[num_fds .. num_fds + 23]. */
struct nx2g_handle_ints {
	uint32_t magic;
	uint32_t abi_version;
	uint32_t id_lo;
	uint32_t id_hi;
	uint32_t size_lo;
	uint32_t size_hi;
	uint32_t width;
	uint32_t height;
	uint32_t layers;
	uint32_t stride;
	uint32_t format_requested;
	uint32_t format_resolved;
	uint32_t usage_lo;
	uint32_t usage_hi;
	uint32_t plane_offset[3];
	uint32_t plane_stride[3];
	uint32_t meta_size;
	uint32_t reserved_size_lo;
	uint32_t reserved_size_hi;
	uint32_t checksum;
};

NX2G_STATIC_ASSERT(sizeof(struct nx2g_handle_ints) == NX2G_HANDLE_NUM_INTS * sizeof(int32_t),
		   "nx2g_handle_ints size");

struct nx2g_smpte2086 {
	float rx, ry;
	float gx, gy;
	float bx, by;
	float wx, wy;
	float max_lum;
	float min_lum;
};

struct nx2g_cta861_3 {
	float max_cll;
	float max_fall;
};

/* Shared mutable per-buffer metadata stored at offset 0 of meta_fd (memfd).
 * Any client reserved region immediately follows at reserved_offset (64-byte aligned). */
struct nx2g_shared_meta {
	uint32_t magic;
	uint32_t version;
	uint64_t buffer_id;
	uint64_t reserved_offset;
	uint64_t reserved_size;
	char name[NX2G_NAME_MAX];
	int32_t dataspace;
	int32_t blend_mode;
	uint32_t has_smpte2086;
	uint32_t has_cta861_3;
	struct nx2g_smpte2086 smpte2086;
	struct nx2g_cta861_3 cta861_3;
	uint32_t pad[8];
};

#define NX2G_META_RESERVED_OFFSET ((sizeof(struct nx2g_shared_meta) + 63U) & ~63U)

static inline uint64_t nx2g_u64_from_parts(uint32_t lo, uint32_t hi)
{
	return ((uint64_t)hi << 32) | (uint64_t)lo;
}

static inline void nx2g_u64_to_parts(uint64_t v, uint32_t *lo, uint32_t *hi)
{
	*lo = (uint32_t)(v & 0xffffffffULL);
	*hi = (uint32_t)(v >> 32);
}

static inline uint32_t nx2g_handle_checksum(const struct nx2g_handle_ints *in)
{
	const uint8_t *p = (const uint8_t *)in;
	size_t n = offsetof(struct nx2g_handle_ints, checksum);
	uint32_t crc = 0xffffffffU;

	for (size_t i = 0; i < n; i++) {
		crc ^= p[i];
		for (int b = 0; b < 8; b++)
			crc = (crc >> 1) ^ (0xedb88320U & (uint32_t)(-(int32_t)(crc & 1U)));
	}
	return ~crc;
}

static inline int nx2g_handle_buf_fd(const struct nx2g_native_handle *h)
{
	return h->data[0];
}

static inline int nx2g_handle_meta_fd(const struct nx2g_native_handle *h)
{
	return h->data[1];
}

static inline const struct nx2g_handle_ints *nx2g_handle_cints(const struct nx2g_native_handle *h)
{
	return (const struct nx2g_handle_ints *)(const void *)&h->data[NX2G_HANDLE_NUM_FDS];
}

static inline struct nx2g_handle_ints *nx2g_handle_ints_mut(struct nx2g_native_handle *h)
{
	return (struct nx2g_handle_ints *)(void *)&h->data[NX2G_HANDLE_NUM_FDS];
}

#ifdef __cplusplus
}
#endif
#endif
