/* SPDX-License-Identifier: GPL-2.0-or-later
 * Pure-C11 Gralloc allocator and mapper core over /dev/nx2gfx.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#ifndef NX2_GRALLOC_H
#define NX2_GRALLOC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nx2_gralloc_handle.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Matches AIMapper_Error numeric values directly. */
enum nx2g_error {
	NX2G_OK = 0,
	NX2G_ERR_BAD_DESCRIPTOR = 1,
	NX2G_ERR_BAD_BUFFER = 2,
	NX2G_ERR_BAD_VALUE = 3,
	NX2G_ERR_NO_RESOURCES = 5,
	NX2G_ERR_UNSUPPORTED = 7,
};

/* Matches hardware/interfaces/graphics/common/aidl/.../BufferUsage.aidl. */
#define NX2G_USAGE_CPU_READ_MASK           0x000000000000000fULL
#define NX2G_USAGE_CPU_READ_NEVER          0x0000000000000000ULL
#define NX2G_USAGE_CPU_READ_RARELY         0x0000000000000002ULL
#define NX2G_USAGE_CPU_READ_OFTEN          0x0000000000000003ULL
#define NX2G_USAGE_CPU_WRITE_MASK          0x00000000000000f0ULL
#define NX2G_USAGE_CPU_WRITE_NEVER         0x0000000000000000ULL
#define NX2G_USAGE_CPU_WRITE_RARELY        0x0000000000000020ULL
#define NX2G_USAGE_CPU_WRITE_OFTEN         0x0000000000000030ULL
#define NX2G_USAGE_GPU_TEXTURE             (1ULL << 8)
#define NX2G_USAGE_GPU_RENDER_TARGET       (1ULL << 9)
#define NX2G_USAGE_COMPOSER_OVERLAY        (1ULL << 11)
#define NX2G_USAGE_COMPOSER_CLIENT_TARGET  (1ULL << 12)
#define NX2G_USAGE_PROTECTED               (1ULL << 14)
#define NX2G_USAGE_COMPOSER_CURSOR         (1ULL << 15)
#define NX2G_USAGE_VIDEO_ENCODER           (1ULL << 16)
#define NX2G_USAGE_CAMERA_OUTPUT           (1ULL << 17)
#define NX2G_USAGE_CAMERA_INPUT            (1ULL << 18)
#define NX2G_USAGE_RENDERSCRIPT            (1ULL << 20)
#define NX2G_USAGE_VIDEO_DECODER           (1ULL << 22)
#define NX2G_USAGE_SENSOR_DIRECT_DATA      (1ULL << 23)
#define NX2G_USAGE_GPU_DATA_BUFFER         (1ULL << 24)
#define NX2G_USAGE_GPU_CUBE_MAP            (1ULL << 25)
#define NX2G_USAGE_GPU_MIPMAP_COMPLETE     (1ULL << 26)
#define NX2G_USAGE_HW_IMAGE_ENCODER        (1ULL << 27)
#define NX2G_USAGE_FRONT_BUFFER            (1ULL << 32)
#define NX2G_USAGE_NPU                     (1ULL << 33)

/* Matches hardware/interfaces/graphics/common/aidl/.../StandardMetadataType.aidl. */
enum nx2g_std_meta {
	NX2G_META_INVALID = 0,
	NX2G_META_BUFFER_ID = 1,
	NX2G_META_NAME = 2,
	NX2G_META_WIDTH = 3,
	NX2G_META_HEIGHT = 4,
	NX2G_META_LAYER_COUNT = 5,
	NX2G_META_PIXEL_FORMAT_REQUESTED = 6,
	NX2G_META_PIXEL_FORMAT_FOURCC = 7,
	NX2G_META_PIXEL_FORMAT_MODIFIER = 8,
	NX2G_META_USAGE = 9,
	NX2G_META_ALLOCATION_SIZE = 10,
	NX2G_META_PROTECTED_CONTENT = 11,
	NX2G_META_COMPRESSION = 12,
	NX2G_META_INTERLACED = 13,
	NX2G_META_CHROMA_SITING = 14,
	NX2G_META_PLANE_LAYOUTS = 15,
	NX2G_META_CROP = 16,
	NX2G_META_DATASPACE = 17,
	NX2G_META_BLEND_MODE = 18,
	NX2G_META_SMPTE2086 = 19,
	NX2G_META_CTA861_3 = 20,
	NX2G_META_SMPTE2094_40 = 21,
	NX2G_META_SMPTE2094_10 = 22,
	NX2G_META_STRIDE = 23,
	NX2G_META_SMPTE2094_50 = 24,
};

/* Matches BlendMode.aidl */
enum nx2g_blend_mode {
	NX2G_BLEND_INVALID = 0,
	NX2G_BLEND_NONE = 1,
	NX2G_BLEND_PREMULTIPLIED = 2,
	NX2G_BLEND_COVERAGE = 3,
};

/* Matches PlaneLayoutComponentType.aidl */
enum nx2g_comp_type {
	NX2G_COMP_Y = 1 << 0,
	NX2G_COMP_CB = 1 << 1,
	NX2G_COMP_CR = 1 << 2,
	NX2G_COMP_R = 1 << 10,
	NX2G_COMP_G = 1 << 11,
	NX2G_COMP_B = 1 << 12,
	NX2G_COMP_RAW = 1 << 20,
	NX2G_COMP_A = 1 << 30,
};

/* Matches ChromaSiting.aidl */
enum nx2g_chroma_siting {
	NX2G_CHROMA_NONE = 0,
	NX2G_CHROMA_UNKNOWN = 1,
	NX2G_CHROMA_SITED_INTERSTITIAL = 2,
};

/* Matches ARect byte-for-byte. */
struct nx2g_rect {
	int32_t left;
	int32_t top;
	int32_t right;
	int32_t bottom;
};

struct nx2g_desc {
	char name[NX2G_NAME_MAX];
	int32_t width;
	int32_t height;
	int32_t layers;
	uint32_t format;
	uint64_t usage;
	int64_t reserved_size;
	size_t extra_option_count;
};

struct nx2g_plane_component {
	int64_t type;
	int64_t offset_bits;
	int64_t size_bits;
};

struct nx2g_plane_layout {
	uint32_t num_components;
	struct nx2g_plane_component components[4];
	int64_t offset_bytes;
	int64_t sample_inc_bits;
	int64_t stride_bytes;
	int64_t width_samples;
	int64_t height_samples;
	int64_t total_size_bytes;
	int64_t h_subsampling;
	int64_t v_subsampling;
};

/* Matches AIMapper_MetadataType byte-for-byte. */
struct nx2g_meta_type {
	const char *name;
	int64_t value;
};

/* Matches AIMapper_MetadataTypeDescription byte-for-byte. */
struct nx2g_meta_desc {
	struct nx2g_meta_type type;
	const char *description;
	bool is_gettable;
	bool is_settable;
	uint8_t reserved[32];
};

typedef void (*nx2g_dump_cb)(void *ctx, struct nx2g_meta_type type, const void *value, size_t size);
typedef void (*nx2g_begin_dump_cb)(void *ctx);

/* ---- Format & descriptor validation ---- */
int nx2g_validate_desc(const struct nx2g_desc *desc, uint32_t *out_resolved_fmt);
bool nx2g_is_supported(const struct nx2g_desc *desc);
uint32_t nx2g_format_fourcc(uint32_t resolved_fmt);
int64_t nx2g_format_chroma_siting(uint32_t resolved_fmt);
int nx2g_format_bpp(uint32_t resolved_fmt);
int nx2g_build_plane_layouts(uint32_t resolved_fmt, uint32_t width, uint32_t height, uint32_t stride,
			     uint64_t size, const uint32_t plane_offset[3], const uint32_t plane_stride[3],
			     struct nx2g_plane_layout out_planes[3], uint32_t *out_num_planes);
int nx2g_validate_handle_struct(const struct nx2g_native_handle *raw);

/* ---- Allocator ---- */
int nx2g_alloc(const struct nx2g_desc *desc, uint32_t count,
	       struct nx2g_native_handle **out_handles, uint32_t *out_stride);
void nx2g_raw_handle_free(struct nx2g_native_handle *h);

/* ---- Mapper (AIMapper V5 semantics) ---- */
int nx2g_import(const struct nx2g_native_handle *raw, const struct nx2g_native_handle **out_imported);
int nx2g_free(const struct nx2g_native_handle *imported);
int nx2g_get_transport_size(const struct nx2g_native_handle *imported, uint32_t *out_fds, uint32_t *out_ints);
int nx2g_lock(const struct nx2g_native_handle *imported, uint64_t cpu_usage, struct nx2g_rect region,
	      int acquire_fence, void **out_data);
int nx2g_unlock(const struct nx2g_native_handle *imported, int *out_release_fence);
int nx2g_flush_locked(const struct nx2g_native_handle *imported);
int nx2g_reread_locked(const struct nx2g_native_handle *imported);

int32_t nx2g_get_metadata(const struct nx2g_native_handle *imported, struct nx2g_meta_type type,
			  void *dest, size_t dest_size);
int32_t nx2g_get_standard_metadata(const struct nx2g_native_handle *imported, int64_t std_type,
				   void *dest, size_t dest_size);
int nx2g_set_metadata(const struct nx2g_native_handle *imported, struct nx2g_meta_type type,
		      const void *data, size_t data_size);
int nx2g_set_standard_metadata(const struct nx2g_native_handle *imported, int64_t std_type,
			       const void *data, size_t data_size);
int nx2g_list_supported_metadata(const struct nx2g_meta_desc **out_list, size_t *out_count);
int nx2g_dump_buffer(const struct nx2g_native_handle *imported, nx2g_dump_cb cb, void *ctx);
int nx2g_dump_all_buffers(nx2g_begin_dump_cb begin_cb, nx2g_dump_cb cb, void *ctx);
int nx2g_get_reserved_region(const struct nx2g_native_handle *imported, void **out_region, uint64_t *out_size);

/* Pure metadata encode/decode helpers (also callable by tests without /dev/nx2gfx). */
int32_t nx2g_encode_std_meta(const struct nx2g_handle_ints *ints, const struct nx2g_shared_meta *meta,
			     int64_t std_type, void *dest, size_t dest_size);
int nx2g_apply_std_meta(struct nx2g_shared_meta *meta, int64_t std_type, const void *data, size_t data_size);

#ifdef __cplusplus
}
#endif
#endif
