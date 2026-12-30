/* SPDX-License-Identifier: GPL-2.0-or-later
 * Format, usage, fourcc, plane layout and handle validation for NX2Phone Gralloc.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "../../../common/nx2p_gfx.h"
#include "nx2_gralloc.h"

#define NX2G_MAX_DIM       16384U
#define NX2G_MAX_BLOB_SIZE (256U << 20)

#define NX2G_FOURCC(a, b, c, d) \
	((uint32_t)(a) | ((uint32_t)(b) << 8) | ((uint32_t)(c) << 16) | ((uint32_t)(d) << 24))

/* DRM FourCC values from Linux include/uapi/drm/drm_fourcc.h. */
#define NX2G_DRM_FORMAT_R8              NX2G_FOURCC('R', '8', ' ', ' ')
#define NX2G_DRM_FORMAT_RGB565          NX2G_FOURCC('R', 'G', '1', '6')
#define NX2G_DRM_FORMAT_ABGR8888        NX2G_FOURCC('A', 'B', '2', '4')
#define NX2G_DRM_FORMAT_XBGR8888        NX2G_FOURCC('X', 'B', '2', '4')
#define NX2G_DRM_FORMAT_ARGB8888        NX2G_FOURCC('A', 'R', '2', '4')
#define NX2G_DRM_FORMAT_ABGR2101010     NX2G_FOURCC('A', 'B', '3', '0')
#define NX2G_DRM_FORMAT_ABGR16161616F   NX2G_FOURCC('A', 'B', '4', 'H')
#define NX2G_DRM_FORMAT_NV12            NX2G_FOURCC('N', 'V', '1', '2')
#define NX2G_DRM_FORMAT_YVU420          NX2G_FOURCC('Y', 'V', '1', '2')

#define NX2G_SUPPORTED_NON_CPU_USAGE \
	(NX2G_USAGE_GPU_TEXTURE | NX2G_USAGE_GPU_RENDER_TARGET | \
	 NX2G_USAGE_COMPOSER_OVERLAY | NX2G_USAGE_COMPOSER_CLIENT_TARGET | \
	 NX2G_USAGE_COMPOSER_CURSOR | NX2G_USAGE_VIDEO_ENCODER | \
	 NX2G_USAGE_VIDEO_DECODER | NX2G_USAGE_GPU_DATA_BUFFER | \
	 NX2G_USAGE_FRONT_BUFFER)

static bool cpu_nibble_valid(uint64_t nib)
{
	return nib == 0 || nib == 2 || nib == 3;
}

static bool usage_bits_supported(uint64_t usage)
{
	uint64_t cpu_r = usage & NX2G_USAGE_CPU_READ_MASK;
	uint64_t cpu_w = (usage & NX2G_USAGE_CPU_WRITE_MASK) >> 4;
	uint64_t rest = usage & ~(NX2G_USAGE_CPU_READ_MASK | NX2G_USAGE_CPU_WRITE_MASK);

	if (!cpu_nibble_valid(cpu_r) || !cpu_nibble_valid(cpu_w))
		return false;
	if ((rest & ~NX2G_SUPPORTED_NON_CPU_USAGE) != 0)
		return false;
	return true;
}

static bool format_supported(uint32_t fmt)
{
	switch (fmt) {
	case NX2P_FMT_RGBA_8888:
	case NX2P_FMT_RGBX_8888:
	case NX2P_FMT_RGB_565:
	case NX2P_FMT_BGRA_8888:
	case NX2P_FMT_RGBA_FP16:
	case NX2P_FMT_BLOB:
	case NX2P_FMT_IMPLEMENTATION:
	case NX2P_FMT_YCBCR_420_888:
	case NX2P_FMT_RGBA_1010102:
	case NX2P_FMT_R_8:
	case NX2P_FMT_YV12:
		return true;
	default:
		return false;
	}
}

int nx2g_validate_desc(const struct nx2g_desc *desc, uint32_t *out_resolved_fmt)
{
	uint32_t resolved;

	if (!desc)
		return NX2G_ERR_BAD_DESCRIPTOR;
	if (desc->width <= 0 || desc->height <= 0 || desc->layers <= 0 || desc->reserved_size < 0)
		return NX2G_ERR_BAD_DESCRIPTOR;
	if (desc->format == 0)
		return NX2G_ERR_BAD_DESCRIPTOR;

	if (desc->extra_option_count > 0)
		return NX2G_ERR_UNSUPPORTED;
	if (desc->layers != 1)
		return NX2G_ERR_UNSUPPORTED;
	if ((uint64_t)desc->reserved_size > NX2G_MAX_RESERVED_SIZE)
		return NX2G_ERR_UNSUPPORTED;
	if (!format_supported(desc->format))
		return NX2G_ERR_UNSUPPORTED;
	if (!usage_bits_supported(desc->usage))
		return NX2G_ERR_UNSUPPORTED;

	resolved = (desc->format == NX2P_FMT_IMPLEMENTATION) ? NX2P_FMT_RGBA_8888 : desc->format;

	if (resolved == NX2P_FMT_BLOB) {
		if (desc->height != 1 || (uint32_t)desc->width > NX2G_MAX_BLOB_SIZE)
			return NX2G_ERR_BAD_DESCRIPTOR;
		/* common/nx2p_gfx.h: BLOB is never a texture or display surface. */
		if (desc->usage & (NX2G_USAGE_GPU_TEXTURE | NX2G_USAGE_GPU_RENDER_TARGET |
				   NX2G_USAGE_COMPOSER_OVERLAY | NX2G_USAGE_COMPOSER_CLIENT_TARGET |
				   NX2G_USAGE_COMPOSER_CURSOR))
			return NX2G_ERR_UNSUPPORTED;
	} else {
		if ((uint32_t)desc->width > NX2G_MAX_DIM || (uint32_t)desc->height > NX2G_MAX_DIM)
			return NX2G_ERR_UNSUPPORTED;
		if (desc->usage & NX2G_USAGE_GPU_DATA_BUFFER)
			return NX2G_ERR_UNSUPPORTED;
	}

	if (resolved == NX2P_FMT_YCBCR_420_888 || resolved == NX2P_FMT_YV12) {
		if (desc->usage & (NX2G_USAGE_GPU_RENDER_TARGET | NX2G_USAGE_COMPOSER_CLIENT_TARGET |
				   NX2G_USAGE_COMPOSER_CURSOR))
			return NX2G_ERR_UNSUPPORTED;
		if (resolved == NX2P_FMT_YV12 && ((desc->width & 1) != 0 || (desc->height & 1) != 0))
			return NX2G_ERR_UNSUPPORTED;
	}

	if (resolved == NX2P_FMT_R_8) {
		if (desc->usage & (NX2G_USAGE_COMPOSER_CLIENT_TARGET | NX2G_USAGE_COMPOSER_CURSOR))
			return NX2G_ERR_UNSUPPORTED;
	}

	if (out_resolved_fmt)
		*out_resolved_fmt = resolved;
	return NX2G_OK;
}

bool nx2g_is_supported(const struct nx2g_desc *desc)
{
	return nx2g_validate_desc(desc, NULL) == NX2G_OK;
}

uint32_t nx2g_format_fourcc(uint32_t resolved_fmt)
{
	switch (resolved_fmt) {
	case NX2P_FMT_RGBA_8888:      return NX2G_DRM_FORMAT_ABGR8888;
	case NX2P_FMT_RGBX_8888:      return NX2G_DRM_FORMAT_XBGR8888;
	case NX2P_FMT_RGB_565:        return NX2G_DRM_FORMAT_RGB565;
	case NX2P_FMT_BGRA_8888:      return NX2G_DRM_FORMAT_ARGB8888;
	case NX2P_FMT_RGBA_FP16:      return NX2G_DRM_FORMAT_ABGR16161616F;
	case NX2P_FMT_RGBA_1010102:   return NX2G_DRM_FORMAT_ABGR2101010;
	case NX2P_FMT_R_8:            return NX2G_DRM_FORMAT_R8;
	case NX2P_FMT_BLOB:           return NX2G_DRM_FORMAT_R8;
	case NX2P_FMT_YCBCR_420_888:  return NX2G_DRM_FORMAT_NV12;
	case NX2P_FMT_YV12:           return NX2G_DRM_FORMAT_YVU420;
	default:                      return 0;
	}
}

int64_t nx2g_format_chroma_siting(uint32_t resolved_fmt)
{
	if (resolved_fmt == NX2P_FMT_YCBCR_420_888 || resolved_fmt == NX2P_FMT_YV12)
		return NX2G_CHROMA_SITED_INTERSTITIAL;
	return NX2G_CHROMA_NONE;
}

int nx2g_format_bpp(uint32_t resolved_fmt)
{
	switch (resolved_fmt) {
	case NX2P_FMT_R_8:
	case NX2P_FMT_BLOB:
		return 1;
	case NX2P_FMT_RGB_565:
		return 2;
	case NX2P_FMT_RGBA_8888:
	case NX2P_FMT_RGBX_8888:
	case NX2P_FMT_BGRA_8888:
	case NX2P_FMT_RGBA_1010102:
		return 4;
	case NX2P_FMT_RGBA_FP16:
		return 8;
	default:
		return 0;
	}
}

int nx2g_build_plane_layouts(uint32_t resolved_fmt, uint32_t width, uint32_t height, uint32_t stride,
			     uint64_t size, const uint32_t plane_offset[3], const uint32_t plane_stride[3],
			     struct nx2g_plane_layout out_planes[3], uint32_t *out_num_planes)
{
	if (!out_planes || !out_num_planes || width == 0 || height == 0 || stride < width)
		return NX2G_ERR_BAD_VALUE;

	memset(out_planes, 0, sizeof(struct nx2g_plane_layout) * 3U);

	if (resolved_fmt == NX2P_FMT_YCBCR_420_888) {
		uint32_t cw = (width + 1U) / 2U;
		uint32_t ch = (height + 1U) / 2U;
		uint64_t y_stride = plane_stride[0] ? plane_stride[0] : stride;
		uint64_t uv_stride = plane_stride[1] ? plane_stride[1] : y_stride;
		uint64_t y_size = y_stride * height;
		uint64_t uv_size = uv_stride * ch;

		if (y_stride < width || uv_stride < (uint64_t)cw * 2U)
			return NX2G_ERR_BAD_VALUE;
		if ((uint64_t)plane_offset[0] + y_size > size ||
		    (uint64_t)plane_offset[1] + uv_size > size)
			return NX2G_ERR_BAD_VALUE;

		out_planes[0].num_components = 1;
		out_planes[0].components[0] = (struct nx2g_plane_component){ NX2G_COMP_Y, 0, 8 };
		out_planes[0].offset_bytes = plane_offset[0];
		out_planes[0].sample_inc_bits = 8;
		out_planes[0].stride_bytes = (int64_t)y_stride;
		out_planes[0].width_samples = width;
		out_planes[0].height_samples = height;
		out_planes[0].total_size_bytes = (int64_t)y_size;
		out_planes[0].h_subsampling = 1;
		out_planes[0].v_subsampling = 1;

		/* NV12: Cb at bit 0, Cr at bit 8 in a 16-bit interleaved chroma sample. */
		out_planes[1].num_components = 2;
		out_planes[1].components[0] = (struct nx2g_plane_component){ NX2G_COMP_CB, 0, 8 };
		out_planes[1].components[1] = (struct nx2g_plane_component){ NX2G_COMP_CR, 8, 8 };
		out_planes[1].offset_bytes = plane_offset[1];
		out_planes[1].sample_inc_bits = 16;
		out_planes[1].stride_bytes = (int64_t)uv_stride;
		out_planes[1].width_samples = cw;
		out_planes[1].height_samples = ch;
		out_planes[1].total_size_bytes = (int64_t)uv_size;
		out_planes[1].h_subsampling = 2;
		out_planes[1].v_subsampling = 2;

		*out_num_planes = 2;
		return NX2G_OK;
	}

	if (resolved_fmt == NX2P_FMT_YV12) {
		uint32_t cw = width / 2U;
		uint32_t ch = height / 2U;
		uint64_t y_stride = plane_stride[0] ? plane_stride[0] : stride;
		uint64_t cr_stride = plane_stride[1];
		uint64_t cb_stride = plane_stride[2];
		uint64_t y_size = y_stride * height;
		uint64_t cr_size = cr_stride * ch;
		uint64_t cb_size = cb_stride * ch;

		if (cw == 0 || ch == 0 || y_stride < width || cr_stride < cw || cb_stride < cw)
			return NX2G_ERR_BAD_VALUE;
		if ((uint64_t)plane_offset[0] + y_size > size ||
		    (uint64_t)plane_offset[1] + cr_size > size ||
		    (uint64_t)plane_offset[2] + cb_size > size)
			return NX2G_ERR_BAD_VALUE;

		out_planes[0].num_components = 1;
		out_planes[0].components[0] = (struct nx2g_plane_component){ NX2G_COMP_Y, 0, 8 };
		out_planes[0].offset_bytes = plane_offset[0];
		out_planes[0].sample_inc_bits = 8;
		out_planes[0].stride_bytes = (int64_t)y_stride;
		out_planes[0].width_samples = width;
		out_planes[0].height_samples = height;
		out_planes[0].total_size_bytes = (int64_t)y_size;
		out_planes[0].h_subsampling = 1;
		out_planes[0].v_subsampling = 1;

		/* YV12 order per PixelFormat.aidl: Y, Cr, Cb. */
		out_planes[1].num_components = 1;
		out_planes[1].components[0] = (struct nx2g_plane_component){ NX2G_COMP_CR, 0, 8 };
		out_planes[1].offset_bytes = plane_offset[1];
		out_planes[1].sample_inc_bits = 8;
		out_planes[1].stride_bytes = (int64_t)cr_stride;
		out_planes[1].width_samples = cw;
		out_planes[1].height_samples = ch;
		out_planes[1].total_size_bytes = (int64_t)cr_size;
		out_planes[1].h_subsampling = 2;
		out_planes[1].v_subsampling = 2;

		out_planes[2].num_components = 1;
		out_planes[2].components[0] = (struct nx2g_plane_component){ NX2G_COMP_CB, 0, 8 };
		out_planes[2].offset_bytes = plane_offset[2];
		out_planes[2].sample_inc_bits = 8;
		out_planes[2].stride_bytes = (int64_t)cb_stride;
		out_planes[2].width_samples = cw;
		out_planes[2].height_samples = ch;
		out_planes[2].total_size_bytes = (int64_t)cb_size;
		out_planes[2].h_subsampling = 2;
		out_planes[2].v_subsampling = 2;

		*out_num_planes = 3;
		return NX2G_OK;
	}

	int bpp = nx2g_format_bpp(resolved_fmt);
	if (bpp <= 0)
		return NX2G_ERR_BAD_VALUE;

	uint64_t row_bytes = (uint64_t)stride * (uint64_t)bpp;
	uint64_t plane_bytes = row_bytes * (uint64_t)height;
	if (plane_bytes > size)
		return NX2G_ERR_BAD_VALUE;

	struct nx2g_plane_layout *pl = &out_planes[0];
	pl->offset_bytes = 0;
	pl->sample_inc_bits = (int64_t)bpp * 8;
	pl->stride_bytes = (int64_t)row_bytes;
	pl->width_samples = width;
	pl->height_samples = height;
	pl->total_size_bytes = (int64_t)plane_bytes;
	pl->h_subsampling = 1;
	pl->v_subsampling = 1;

	switch (resolved_fmt) {
	case NX2P_FMT_RGBA_8888:
		pl->num_components = 4;
		pl->components[0] = (struct nx2g_plane_component){ NX2G_COMP_R, 0, 8 };
		pl->components[1] = (struct nx2g_plane_component){ NX2G_COMP_G, 8, 8 };
		pl->components[2] = (struct nx2g_plane_component){ NX2G_COMP_B, 16, 8 };
		pl->components[3] = (struct nx2g_plane_component){ NX2G_COMP_A, 24, 8 };
		break;
	case NX2P_FMT_RGBX_8888:
		pl->num_components = 3;
		pl->components[0] = (struct nx2g_plane_component){ NX2G_COMP_R, 0, 8 };
		pl->components[1] = (struct nx2g_plane_component){ NX2G_COMP_G, 8, 8 };
		pl->components[2] = (struct nx2g_plane_component){ NX2G_COMP_B, 16, 8 };
		break;
	case NX2P_FMT_BGRA_8888:
		pl->num_components = 4;
		pl->components[0] = (struct nx2g_plane_component){ NX2G_COMP_B, 0, 8 };
		pl->components[1] = (struct nx2g_plane_component){ NX2G_COMP_G, 8, 8 };
		pl->components[2] = (struct nx2g_plane_component){ NX2G_COMP_R, 16, 8 };
		pl->components[3] = (struct nx2g_plane_component){ NX2G_COMP_A, 24, 8 };
		break;
	case NX2P_FMT_RGB_565:
		pl->num_components = 3;
		pl->components[0] = (struct nx2g_plane_component){ NX2G_COMP_B, 0, 5 };
		pl->components[1] = (struct nx2g_plane_component){ NX2G_COMP_G, 5, 6 };
		pl->components[2] = (struct nx2g_plane_component){ NX2G_COMP_R, 11, 5 };
		break;
	case NX2P_FMT_RGBA_FP16:
		pl->num_components = 4;
		pl->components[0] = (struct nx2g_plane_component){ NX2G_COMP_R, 0, 16 };
		pl->components[1] = (struct nx2g_plane_component){ NX2G_COMP_G, 16, 16 };
		pl->components[2] = (struct nx2g_plane_component){ NX2G_COMP_B, 32, 16 };
		pl->components[3] = (struct nx2g_plane_component){ NX2G_COMP_A, 48, 16 };
		break;
	case NX2P_FMT_RGBA_1010102:
		pl->num_components = 4;
		pl->components[0] = (struct nx2g_plane_component){ NX2G_COMP_R, 0, 10 };
		pl->components[1] = (struct nx2g_plane_component){ NX2G_COMP_G, 10, 10 };
		pl->components[2] = (struct nx2g_plane_component){ NX2G_COMP_B, 20, 10 };
		pl->components[3] = (struct nx2g_plane_component){ NX2G_COMP_A, 30, 2 };
		break;
	case NX2P_FMT_R_8:
		pl->num_components = 1;
		pl->components[0] = (struct nx2g_plane_component){ NX2G_COMP_R, 0, 8 };
		break;
	case NX2P_FMT_BLOB:
		pl->num_components = 1;
		pl->components[0] = (struct nx2g_plane_component){ NX2G_COMP_RAW, 0, 8 };
		break;
	default:
		return NX2G_ERR_BAD_VALUE;
	}

	*out_num_planes = 1;
	return NX2G_OK;
}

int nx2g_validate_handle_struct(const struct nx2g_native_handle *raw)
{
	const struct nx2g_handle_ints *in;
	struct nx2g_desc d;
	struct nx2g_plane_layout planes[3];
	uint32_t expected_resolved = 0, nplanes = 0;
	uint64_t id, size, usage, res_size;
	int buf_fd, meta_fd;

	if (!raw)
		return NX2G_ERR_BAD_BUFFER;
	if (raw->version != (int)sizeof(struct nx2g_native_handle))
		return NX2G_ERR_BAD_BUFFER;
	if (raw->num_fds != NX2G_HANDLE_NUM_FDS || raw->num_ints != NX2G_HANDLE_NUM_INTS)
		return NX2G_ERR_BAD_BUFFER;

	in = nx2g_handle_cints(raw);
	if (in->magic != NX2G_HANDLE_MAGIC || in->abi_version != NX2G_HANDLE_ABI_VERSION)
		return NX2G_ERR_BAD_BUFFER;
	if (nx2g_handle_checksum(in) != in->checksum)
		return NX2G_ERR_BAD_BUFFER;

	buf_fd = nx2g_handle_buf_fd(raw);
	meta_fd = nx2g_handle_meta_fd(raw);
	if (buf_fd < 0 || meta_fd < 0 || buf_fd == meta_fd)
		return NX2G_ERR_BAD_BUFFER;

	id = nx2g_u64_from_parts(in->id_lo, in->id_hi);
	size = nx2g_u64_from_parts(in->size_lo, in->size_hi);
	usage = nx2g_u64_from_parts(in->usage_lo, in->usage_hi);
	res_size = nx2g_u64_from_parts(in->reserved_size_lo, in->reserved_size_hi);
	if (id == 0 || size == 0)
		return NX2G_ERR_BAD_BUFFER;
	if (in->meta_size < NX2G_META_RESERVED_OFFSET || in->meta_size > NX2G_MAX_META_SIZE)
		return NX2G_ERR_BAD_BUFFER;
	if (res_size > (uint64_t)in->meta_size - NX2G_META_RESERVED_OFFSET)
		return NX2G_ERR_BAD_BUFFER;
	if (in->width > INT32_MAX || in->height > INT32_MAX || in->layers > INT32_MAX)
		return NX2G_ERR_BAD_BUFFER;

	memset(&d, 0, sizeof(d));
	d.width = (int32_t)in->width;
	d.height = (int32_t)in->height;
	d.layers = (int32_t)in->layers;
	d.format = in->format_requested;
	d.usage = usage;
	d.reserved_size = (int64_t)res_size;
	if (nx2g_validate_desc(&d, &expected_resolved) != NX2G_OK)
		return NX2G_ERR_BAD_BUFFER;
	if (in->format_resolved != expected_resolved)
		return NX2G_ERR_BAD_BUFFER;

	if (nx2g_build_plane_layouts(in->format_resolved, in->width, in->height, in->stride,
				     size, in->plane_offset, in->plane_stride, planes, &nplanes) != NX2G_OK)
		return NX2G_ERR_BAD_BUFFER;

	return NX2G_OK;
}
