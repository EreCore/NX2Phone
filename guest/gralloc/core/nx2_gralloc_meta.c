/* SPDX-License-Identifier: GPL-2.0-or-later
 * StandardMetadataType binary wire encoder/decoder matching AIMapper V5.
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * Byte layout mirrors hardware/interfaces/graphics/mapper/stable-c/implutils/
 * include/android/hardware/graphics/mapper/utils/IMapperMetadataTypes.h so
 * libui's Gralloc5Mapper decodes every field without translation.
 */
#include <limits.h>
#include <stdint.h>
#include <string.h>

#include "nx2_gralloc.h"

#define NX2G_STD_META_NAME        "android.hardware.graphics.common.StandardMetadataType"
#define NX2G_STD_COMPRESSION_NAME "android.hardware.graphics.common.Compression"
#define NX2G_STD_INTERLACED_NAME  "android.hardware.graphics.common.Interlaced"
#define NX2G_STD_CHROMA_NAME      "android.hardware.graphics.common.ChromaSiting"
#define NX2G_STD_COMP_TYPE_NAME   "android.hardware.graphics.common.PlaneLayoutComponentType"

struct meta_writer {
	uint8_t *dst;
	size_t rem;
	int32_t desired;
};

static void mw_init(struct meta_writer *w, void *dst, size_t size)
{
	w->dst = (uint8_t *)dst;
	w->rem = dst ? size : 0;
	w->desired = 0;
}

static void *mw_reserve(struct meta_writer *w, size_t n)
{
	if (w->desired < 0)
		return NULL;
	if (n > (size_t)INT32_MAX - (size_t)w->desired) {
		w->desired = -NX2G_ERR_BAD_VALUE;
		w->rem = 0;
		return NULL;
	}
	w->desired += (int32_t)n;
	if (n > w->rem) {
		w->rem = 0;
		return NULL;
	}
	void *p = w->dst;
	w->dst += n;
	w->rem -= n;
	return p;
}

static void mw_bytes(struct meta_writer *w, const void *src, size_t n)
{
	void *p = mw_reserve(w, n);
	if (p && n > 0)
		memcpy(p, src, n);
}

static void mw_u32(struct meta_writer *w, uint32_t v) { mw_bytes(w, &v, sizeof(v)); }
static void mw_i32(struct meta_writer *w, int32_t v)  { mw_bytes(w, &v, sizeof(v)); }
static void mw_u64(struct meta_writer *w, uint64_t v) { mw_bytes(w, &v, sizeof(v)); }
static void mw_i64(struct meta_writer *w, int64_t v)  { mw_bytes(w, &v, sizeof(v)); }
static void mw_f32(struct meta_writer *w, float v)    { mw_bytes(w, &v, sizeof(v)); }

static void mw_str(struct meta_writer *w, const char *s, size_t len)
{
	mw_i64(w, (int64_t)len);
	mw_bytes(w, s, len);
}

static void mw_ext(struct meta_writer *w, const char *name, int64_t val)
{
	mw_str(w, name, strlen(name));
	mw_i64(w, val);
}

static void mw_header(struct meta_writer *w, int64_t std_type)
{
	mw_ext(w, NX2G_STD_META_NAME, std_type);
}

struct meta_reader {
	const uint8_t *src;
	size_t rem;
	bool ok;
};

static void mr_init(struct meta_reader *r, const void *src, size_t size)
{
	r->src = (const uint8_t *)src;
	r->rem = size;
	r->ok = (src != NULL);
}

static const void *mr_take(struct meta_reader *r, size_t n)
{
	if (!r->ok || n > r->rem) {
		r->ok = false;
		return NULL;
	}
	const void *p = r->src;
	r->src += n;
	r->rem -= n;
	return p;
}

static int64_t mr_i64(struct meta_reader *r)
{
	int64_t v = 0;
	const void *p = mr_take(r, sizeof(v));
	if (p)
		memcpy(&v, p, sizeof(v));
	return v;
}

static int32_t mr_i32(struct meta_reader *r)
{
	int32_t v = 0;
	const void *p = mr_take(r, sizeof(v));
	if (p)
		memcpy(&v, p, sizeof(v));
	return v;
}

static float mr_f32(struct meta_reader *r)
{
	float v = 0.0f;
	const void *p = mr_take(r, sizeof(v));
	if (p)
		memcpy(&v, p, sizeof(v));
	return v;
}

static void mr_check_header(struct meta_reader *r, int64_t expected_type)
{
	size_t want_len = strlen(NX2G_STD_META_NAME);
	int64_t slen = mr_i64(r);
	if (!r->ok || slen != (int64_t)want_len) {
		r->ok = false;
		return;
	}
	const void *s = mr_take(r, want_len);
	if (!s || memcmp(s, NX2G_STD_META_NAME, want_len) != 0) {
		r->ok = false;
		return;
	}
	int64_t got_type = mr_i64(r);
	if (!r->ok || got_type != expected_type)
		r->ok = false;
}

static size_t bounded_strlen(const char *s, size_t cap)
{
	size_t n = 0;
	while (n < cap && s[n] != '\0')
		n++;
	return n;
}

int32_t nx2g_encode_std_meta(const struct nx2g_handle_ints *ints, const struct nx2g_shared_meta *meta,
			     int64_t std_type, void *dest, size_t dest_size)
{
	struct meta_writer w;
	struct nx2g_plane_layout planes[3];
	uint32_t nplanes = 0;

	if (!ints || !meta)
		return -NX2G_ERR_BAD_BUFFER;
	if (!dest && dest_size != 0)
		return -NX2G_ERR_BAD_VALUE;

	mw_init(&w, dest, dest_size);

	switch (std_type) {
	case NX2G_META_BUFFER_ID:
		mw_header(&w, std_type);
		mw_u64(&w, nx2g_u64_from_parts(ints->id_lo, ints->id_hi));
		return w.desired;

	case NX2G_META_NAME: {
		size_t nlen = bounded_strlen(meta->name, sizeof(meta->name) - 1U);
		mw_header(&w, std_type);
		mw_str(&w, meta->name, nlen);
		return w.desired;
	}

	case NX2G_META_WIDTH:
		mw_header(&w, std_type);
		mw_u64(&w, ints->width);
		return w.desired;

	case NX2G_META_HEIGHT:
		mw_header(&w, std_type);
		mw_u64(&w, ints->height);
		return w.desired;

	case NX2G_META_LAYER_COUNT:
		mw_header(&w, std_type);
		mw_u64(&w, ints->layers);
		return w.desired;

	case NX2G_META_PIXEL_FORMAT_REQUESTED:
		mw_header(&w, std_type);
		mw_i32(&w, (int32_t)ints->format_requested);
		return w.desired;

	case NX2G_META_PIXEL_FORMAT_FOURCC:
		mw_header(&w, std_type);
		mw_u32(&w, nx2g_format_fourcc(ints->format_resolved));
		return w.desired;

	case NX2G_META_PIXEL_FORMAT_MODIFIER:
		mw_header(&w, std_type);
		mw_u64(&w, 0ULL); /* DRM_FORMAT_MOD_LINEAR */
		return w.desired;

	case NX2G_META_USAGE:
		mw_header(&w, std_type);
		mw_u64(&w, nx2g_u64_from_parts(ints->usage_lo, ints->usage_hi));
		return w.desired;

	case NX2G_META_ALLOCATION_SIZE:
		mw_header(&w, std_type);
		mw_u64(&w, nx2g_u64_from_parts(ints->size_lo, ints->size_hi));
		return w.desired;

	case NX2G_META_PROTECTED_CONTENT:
		mw_header(&w, std_type);
		mw_u64(&w, 0ULL);
		return w.desired;

	case NX2G_META_COMPRESSION:
		mw_header(&w, std_type);
		mw_ext(&w, NX2G_STD_COMPRESSION_NAME, 0); /* Compression::NONE */
		return w.desired;

	case NX2G_META_INTERLACED:
		mw_header(&w, std_type);
		mw_ext(&w, NX2G_STD_INTERLACED_NAME, 0); /* Interlaced::NONE */
		return w.desired;

	case NX2G_META_CHROMA_SITING:
		mw_header(&w, std_type);
		mw_ext(&w, NX2G_STD_CHROMA_NAME, nx2g_format_chroma_siting(ints->format_resolved));
		return w.desired;

	case NX2G_META_PLANE_LAYOUTS:
		if (nx2g_build_plane_layouts(ints->format_resolved, ints->width, ints->height,
					     ints->stride,
					     nx2g_u64_from_parts(ints->size_lo, ints->size_hi),
					     ints->plane_offset, ints->plane_stride,
					     planes, &nplanes) != NX2G_OK)
			return -NX2G_ERR_BAD_BUFFER;
		mw_header(&w, std_type);
		mw_i64(&w, (int64_t)nplanes);
		for (uint32_t i = 0; i < nplanes; i++) {
			const struct nx2g_plane_layout *pl = &planes[i];
			mw_i64(&w, (int64_t)pl->num_components);
			for (uint32_t j = 0; j < pl->num_components; j++) {
				mw_ext(&w, NX2G_STD_COMP_TYPE_NAME, pl->components[j].type);
				mw_i64(&w, pl->components[j].offset_bits);
				mw_i64(&w, pl->components[j].size_bits);
			}
			mw_i64(&w, pl->offset_bytes);
			mw_i64(&w, pl->sample_inc_bits);
			mw_i64(&w, pl->stride_bytes);
			mw_i64(&w, pl->width_samples);
			mw_i64(&w, pl->height_samples);
			mw_i64(&w, pl->total_size_bytes);
			mw_i64(&w, pl->h_subsampling);
			mw_i64(&w, pl->v_subsampling);
		}
		return w.desired;

	case NX2G_META_CROP:
		if (nx2g_build_plane_layouts(ints->format_resolved, ints->width, ints->height,
					     ints->stride,
					     nx2g_u64_from_parts(ints->size_lo, ints->size_hi),
					     ints->plane_offset, ints->plane_stride,
					     planes, &nplanes) != NX2G_OK)
			return -NX2G_ERR_BAD_BUFFER;
		mw_header(&w, std_type);
		mw_i64(&w, (int64_t)nplanes);
		for (uint32_t i = 0; i < nplanes; i++) {
			mw_i32(&w, 0);
			mw_i32(&w, 0);
			mw_i32(&w, (int32_t)planes[i].width_samples);
			mw_i32(&w, (int32_t)planes[i].height_samples);
		}
		return w.desired;

	case NX2G_META_DATASPACE:
		mw_header(&w, std_type);
		mw_i32(&w, __atomic_load_n(&meta->dataspace, __ATOMIC_ACQUIRE));
		return w.desired;

	case NX2G_META_BLEND_MODE:
		mw_header(&w, std_type);
		mw_i32(&w, __atomic_load_n(&meta->blend_mode, __ATOMIC_ACQUIRE));
		return w.desired;

	case NX2G_META_SMPTE2086:
		if (!__atomic_load_n(&meta->has_smpte2086, __ATOMIC_ACQUIRE))
			return 0;
		mw_header(&w, std_type);
		mw_f32(&w, meta->smpte2086.rx);
		mw_f32(&w, meta->smpte2086.ry);
		mw_f32(&w, meta->smpte2086.gx);
		mw_f32(&w, meta->smpte2086.gy);
		mw_f32(&w, meta->smpte2086.bx);
		mw_f32(&w, meta->smpte2086.by);
		mw_f32(&w, meta->smpte2086.wx);
		mw_f32(&w, meta->smpte2086.wy);
		mw_f32(&w, meta->smpte2086.max_lum);
		mw_f32(&w, meta->smpte2086.min_lum);
		return w.desired;

	case NX2G_META_CTA861_3:
		if (!__atomic_load_n(&meta->has_cta861_3, __ATOMIC_ACQUIRE))
			return 0;
		mw_header(&w, std_type);
		mw_f32(&w, meta->cta861_3.max_cll);
		mw_f32(&w, meta->cta861_3.max_fall);
		return w.desired;

	case NX2G_META_STRIDE:
		mw_header(&w, std_type);
		mw_u32(&w, ints->stride);
		return w.desired;

	default:
		return -NX2G_ERR_UNSUPPORTED;
	}
}

int nx2g_apply_std_meta(struct nx2g_shared_meta *meta, int64_t std_type, const void *data, size_t data_size)
{
	struct meta_reader r;

	if (!meta)
		return NX2G_ERR_BAD_BUFFER;

	switch (std_type) {
	case NX2G_META_BUFFER_ID:
	case NX2G_META_NAME:
	case NX2G_META_WIDTH:
	case NX2G_META_HEIGHT:
	case NX2G_META_LAYER_COUNT:
	case NX2G_META_PIXEL_FORMAT_REQUESTED:
	case NX2G_META_USAGE:
	case NX2G_META_STRIDE:
		/* Constant allocation-time fields can never be modified. */
		return NX2G_ERR_BAD_VALUE;

	case NX2G_META_DATASPACE: {
		int32_t ds;
		mr_init(&r, data, data_size);
		mr_check_header(&r, std_type);
		ds = mr_i32(&r);
		if (!r.ok || r.rem != 0)
			return NX2G_ERR_BAD_VALUE;
		__atomic_store_n(&meta->dataspace, ds, __ATOMIC_RELEASE);
		return NX2G_OK;
	}

	case NX2G_META_BLEND_MODE: {
		int32_t bm;
		mr_init(&r, data, data_size);
		mr_check_header(&r, std_type);
		bm = mr_i32(&r);
		if (!r.ok || r.rem != 0 || bm < NX2G_BLEND_INVALID || bm > NX2G_BLEND_COVERAGE)
			return NX2G_ERR_BAD_VALUE;
		__atomic_store_n(&meta->blend_mode, bm, __ATOMIC_RELEASE);
		return NX2G_OK;
	}

	case NX2G_META_SMPTE2086: {
		struct nx2g_smpte2086 v;
		if (data_size == 0) {
			__atomic_store_n(&meta->has_smpte2086, 0U, __ATOMIC_RELEASE);
			return NX2G_OK;
		}
		mr_init(&r, data, data_size);
		mr_check_header(&r, std_type);
		v.rx = mr_f32(&r);
		v.ry = mr_f32(&r);
		v.gx = mr_f32(&r);
		v.gy = mr_f32(&r);
		v.bx = mr_f32(&r);
		v.by = mr_f32(&r);
		v.wx = mr_f32(&r);
		v.wy = mr_f32(&r);
		v.max_lum = mr_f32(&r);
		v.min_lum = mr_f32(&r);
		if (!r.ok || r.rem != 0)
			return NX2G_ERR_BAD_VALUE;
		meta->smpte2086 = v;
		__atomic_store_n(&meta->has_smpte2086, 1U, __ATOMIC_RELEASE);
		return NX2G_OK;
	}

	case NX2G_META_CTA861_3: {
		struct nx2g_cta861_3 v;
		if (data_size == 0) {
			__atomic_store_n(&meta->has_cta861_3, 0U, __ATOMIC_RELEASE);
			return NX2G_OK;
		}
		mr_init(&r, data, data_size);
		mr_check_header(&r, std_type);
		v.max_cll = mr_f32(&r);
		v.max_fall = mr_f32(&r);
		if (!r.ok || r.rem != 0)
			return NX2G_ERR_BAD_VALUE;
		meta->cta861_3 = v;
		__atomic_store_n(&meta->has_cta861_3, 1U, __ATOMIC_RELEASE);
		return NX2G_OK;
	}

	default:
		return NX2G_ERR_UNSUPPORTED;
	}
}

#define STD_DESC(t, settable) \
	{ .type = { NX2G_STD_META_NAME, (t) }, .description = NULL, \
	  .is_gettable = true, .is_settable = (settable), .reserved = { 0 } }

static const struct nx2g_meta_desc g_supported_metadata[] = {
	STD_DESC(NX2G_META_BUFFER_ID, false),
	STD_DESC(NX2G_META_NAME, false),
	STD_DESC(NX2G_META_WIDTH, false),
	STD_DESC(NX2G_META_HEIGHT, false),
	STD_DESC(NX2G_META_LAYER_COUNT, false),
	STD_DESC(NX2G_META_PIXEL_FORMAT_REQUESTED, false),
	STD_DESC(NX2G_META_PIXEL_FORMAT_FOURCC, false),
	STD_DESC(NX2G_META_PIXEL_FORMAT_MODIFIER, false),
	STD_DESC(NX2G_META_USAGE, false),
	STD_DESC(NX2G_META_ALLOCATION_SIZE, false),
	STD_DESC(NX2G_META_PROTECTED_CONTENT, false),
	STD_DESC(NX2G_META_COMPRESSION, false),
	STD_DESC(NX2G_META_INTERLACED, false),
	STD_DESC(NX2G_META_CHROMA_SITING, false),
	STD_DESC(NX2G_META_PLANE_LAYOUTS, false),
	STD_DESC(NX2G_META_CROP, false),
	STD_DESC(NX2G_META_DATASPACE, true),
	STD_DESC(NX2G_META_BLEND_MODE, true),
	STD_DESC(NX2G_META_SMPTE2086, true),
	STD_DESC(NX2G_META_CTA861_3, true),
	STD_DESC(NX2G_META_STRIDE, false),
};

int nx2g_list_supported_metadata(const struct nx2g_meta_desc **out_list, size_t *out_count)
{
	if (!out_list || !out_count)
		return NX2G_ERR_BAD_VALUE;
	*out_list = g_supported_metadata;
	*out_count = sizeof(g_supported_metadata) / sizeof(g_supported_metadata[0]);
	return NX2G_OK;
}
