/* SPDX-License-Identifier: GPL-2.0-or-later
 * Stable-C AIMapper Version 5 HAL library (mapper.nx2.so) wrapping guest/gralloc/core.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#ifndef __clang__
#ifndef _Nonnull
#define _Nonnull
#endif
#ifndef _Nullable
#define _Nullable
#endif
#ifndef _Null_unspecified
#define _Null_unspecified
#endif
#endif

#include <stddef.h>
#include <stdint.h>

#include <android/hardware/graphics/mapper/IMapper.h>
#include <android/rect.h>
#include <cutils/native_handle.h>

#include "../core/nx2_gralloc.h"

static_assert(sizeof(native_handle_t) == sizeof(nx2g_native_handle),
	      "native_handle_t layout mismatch");
static_assert(sizeof(ARect) == sizeof(nx2g_rect), "ARect layout mismatch");
static_assert(sizeof(AIMapper_MetadataType) == sizeof(nx2g_meta_type),
	      "AIMapper_MetadataType layout mismatch");
static_assert(sizeof(AIMapper_MetadataTypeDescription) == sizeof(nx2g_meta_desc),
	      "AIMapper_MetadataTypeDescription layout mismatch");
static_assert(static_cast<int32_t>(AIMAPPER_ERROR_NONE) == NX2G_OK, "NONE mismatch");
static_assert(static_cast<int32_t>(AIMAPPER_ERROR_BAD_DESCRIPTOR) == NX2G_ERR_BAD_DESCRIPTOR,
	      "BAD_DESCRIPTOR mismatch");
static_assert(static_cast<int32_t>(AIMAPPER_ERROR_BAD_BUFFER) == NX2G_ERR_BAD_BUFFER,
	      "BAD_BUFFER mismatch");
static_assert(static_cast<int32_t>(AIMAPPER_ERROR_BAD_VALUE) == NX2G_ERR_BAD_VALUE,
	      "BAD_VALUE mismatch");
static_assert(static_cast<int32_t>(AIMAPPER_ERROR_NO_RESOURCES) == NX2G_ERR_NO_RESOURCES,
	      "NO_RESOURCES mismatch");
static_assert(static_cast<int32_t>(AIMAPPER_ERROR_UNSUPPORTED) == NX2G_ERR_UNSUPPORTED,
	      "UNSUPPORTED mismatch");

namespace {

const nx2g_native_handle *to_nx2g(const native_handle_t *h)
{
	return reinterpret_cast<const nx2g_native_handle *>(h);
}

AIMapper_Error map_import_buffer(const native_handle_t *_Nonnull handle,
				 buffer_handle_t _Nullable *_Nonnull out_handle)
{
	const nx2g_native_handle *imported = nullptr;
	int err = nx2g_import(to_nx2g(handle), &imported);

	if (out_handle)
		*out_handle = reinterpret_cast<buffer_handle_t>(imported);
	return static_cast<AIMapper_Error>(err);
}

AIMapper_Error map_free_buffer(buffer_handle_t _Nonnull buffer)
{
	return static_cast<AIMapper_Error>(nx2g_free(to_nx2g(buffer)));
}

AIMapper_Error map_get_transport_size(buffer_handle_t _Nonnull buffer,
				      uint32_t *_Nonnull out_num_fds,
				      uint32_t *_Nonnull out_num_ints)
{
	return static_cast<AIMapper_Error>(
		nx2g_get_transport_size(to_nx2g(buffer), out_num_fds, out_num_ints));
}

AIMapper_Error map_lock(buffer_handle_t _Nonnull buffer, uint64_t cpu_usage,
			ARect access_region, int acquire_fence,
			void *_Nullable *_Nonnull out_data)
{
	nx2g_rect r = { access_region.left, access_region.top, access_region.right,
			access_region.bottom };

	return static_cast<AIMapper_Error>(
		nx2g_lock(to_nx2g(buffer), cpu_usage, r, acquire_fence, out_data));
}

AIMapper_Error map_unlock(buffer_handle_t _Nonnull buffer, int *_Nonnull release_fence)
{
	return static_cast<AIMapper_Error>(nx2g_unlock(to_nx2g(buffer), release_fence));
}

AIMapper_Error map_flush_locked_buffer(buffer_handle_t _Nonnull buffer)
{
	return static_cast<AIMapper_Error>(nx2g_flush_locked(to_nx2g(buffer)));
}

AIMapper_Error map_reread_locked_buffer(buffer_handle_t _Nonnull buffer)
{
	return static_cast<AIMapper_Error>(nx2g_reread_locked(to_nx2g(buffer)));
}

int32_t map_get_metadata(buffer_handle_t _Nonnull buffer, AIMapper_MetadataType metadata_type,
			 void *_Nullable dest_buffer, size_t dest_buffer_size)
{
	nx2g_meta_type t = { metadata_type.name, metadata_type.value };

	return nx2g_get_metadata(to_nx2g(buffer), t, dest_buffer, dest_buffer_size);
}

int32_t map_get_standard_metadata(buffer_handle_t _Nonnull buffer, int64_t standard_metadata_type,
				  void *_Nullable dest_buffer, size_t dest_buffer_size)
{
	return nx2g_get_standard_metadata(to_nx2g(buffer), standard_metadata_type,
					  dest_buffer, dest_buffer_size);
}

AIMapper_Error map_set_metadata(buffer_handle_t _Nonnull buffer,
				AIMapper_MetadataType metadata_type,
				const void *_Nonnull metadata, size_t metadata_size)
{
	nx2g_meta_type t = { metadata_type.name, metadata_type.value };

	return static_cast<AIMapper_Error>(
		nx2g_set_metadata(to_nx2g(buffer), t, metadata, metadata_size));
}

AIMapper_Error map_set_standard_metadata(buffer_handle_t _Nonnull buffer,
					 int64_t standard_metadata_type,
					 const void *_Nonnull metadata, size_t metadata_size)
{
	return static_cast<AIMapper_Error>(
		nx2g_set_standard_metadata(to_nx2g(buffer), standard_metadata_type,
					   metadata, metadata_size));
}

AIMapper_Error map_list_supported_metadata_types(
	const AIMapper_MetadataTypeDescription *_Nullable *_Nonnull out_list,
	size_t *_Nonnull out_count)
{
	const nx2g_meta_desc *list = nullptr;
	int err = nx2g_list_supported_metadata(&list, out_count);

	if (out_list)
		*out_list = reinterpret_cast<const AIMapper_MetadataTypeDescription *>(list);
	return static_cast<AIMapper_Error>(err);
}

struct dump_thunk_ctx {
	AIMapper_BeginDumpBufferCallback begin_cb;
	AIMapper_DumpBufferCallback dump_cb;
	void *user_ctx;
};

void thunk_begin_dump(void *ctx)
{
	auto *t = static_cast<dump_thunk_ctx *>(ctx);

	if (t->begin_cb)
		t->begin_cb(t->user_ctx);
}

void thunk_dump(void *ctx, nx2g_meta_type type, const void *value, size_t size)
{
	auto *t = static_cast<dump_thunk_ctx *>(ctx);
	AIMapper_MetadataType m = { type.name, type.value };

	t->dump_cb(t->user_ctx, m, value, size);
}

AIMapper_Error map_dump_buffer(buffer_handle_t _Nonnull buffer,
			       AIMapper_DumpBufferCallback _Nonnull dump_cb,
			       void *_Null_unspecified context)
{
	if (!dump_cb)
		return AIMAPPER_ERROR_BAD_VALUE;
	dump_thunk_ctx thunk = { nullptr, dump_cb, context };

	return static_cast<AIMapper_Error>(
		nx2g_dump_buffer(to_nx2g(buffer), thunk_dump, &thunk));
}

AIMapper_Error map_dump_all_buffers(AIMapper_BeginDumpBufferCallback _Nonnull begin_cb,
				    AIMapper_DumpBufferCallback _Nonnull dump_cb,
				    void *_Null_unspecified context)
{
	if (!begin_cb || !dump_cb)
		return AIMAPPER_ERROR_BAD_VALUE;
	dump_thunk_ctx thunk = { begin_cb, dump_cb, context };

	return static_cast<AIMapper_Error>(
		nx2g_dump_all_buffers(thunk_begin_dump, thunk_dump, &thunk));
}

AIMapper_Error map_get_reserved_region(buffer_handle_t _Nonnull buffer,
				       void *_Nullable *_Nonnull out_region,
				       uint64_t *_Nonnull out_size)
{
	return static_cast<AIMapper_Error>(
		nx2g_get_reserved_region(to_nx2g(buffer), out_region, out_size));
}

AIMapper g_mapper = {
	.version = AIMAPPER_VERSION_5,
	.v5 = {
		.importBuffer = map_import_buffer,
		.freeBuffer = map_free_buffer,
		.getTransportSize = map_get_transport_size,
		.lock = map_lock,
		.unlock = map_unlock,
		.flushLockedBuffer = map_flush_locked_buffer,
		.rereadLockedBuffer = map_reread_locked_buffer,
		.getMetadata = map_get_metadata,
		.getStandardMetadata = map_get_standard_metadata,
		.setMetadata = map_set_metadata,
		.setStandardMetadata = map_set_standard_metadata,
		.listSupportedMetadataTypes = map_list_supported_metadata_types,
		.dumpBuffer = map_dump_buffer,
		.dumpAllBuffers = map_dump_all_buffers,
		.getReservedRegion = map_get_reserved_region,
	},
	.v6 = {},
};

} // namespace

/* Export both symbols: VTS resolves ANDROID_HAL_MAPPER_VERSION while the
 * stable-c README documents ANDROID_HAL_STABLEC_VERSION. */
extern "C" {

uint32_t ANDROID_HAL_MAPPER_VERSION = AIMAPPER_VERSION_5;
uint32_t ANDROID_HAL_STABLEC_VERSION = AIMAPPER_VERSION_5;

AIMapper_Error AIMapper_loadIMapper(AIMapper *_Nullable *_Nonnull out_impl)
{
	if (!out_impl)
		return AIMAPPER_ERROR_BAD_VALUE;
	*out_impl = &g_mapper;
	return AIMAPPER_ERROR_NONE;
}

} // extern "C"
