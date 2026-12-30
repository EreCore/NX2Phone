/* SPDX-License-Identifier: GPL-2.0-or-later
 * AIDL IAllocator (V3) binder service wrapping guest/gralloc/core.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#define LOG_TAG "nx2.gralloc.allocator"

#include <aidl/android/hardware/graphics/allocator/AllocationError.h>
#include <aidl/android/hardware/graphics/allocator/AllocationResult.h>
#include <aidl/android/hardware/graphics/allocator/BnAllocator.h>
#include <aidl/android/hardware/graphics/allocator/BufferDescriptorInfo.h>
#include <aidlcommonsupport/NativeHandle.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <cutils/native_handle.h>
#include <log/log.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "../core/nx2_gralloc.h"

namespace {

using ::aidl::android::hardware::graphics::allocator::AllocationError;
using ::aidl::android::hardware::graphics::allocator::AllocationResult;
using ::aidl::android::hardware::graphics::allocator::BnAllocator;
using ::aidl::android::hardware::graphics::allocator::BufferDescriptorInfo;

nx2g_desc to_nx2g_desc(const BufferDescriptorInfo &info)
{
	nx2g_desc d{};
	size_t n = std::min(info.name.size(), sizeof(d.name) - 1U);

	std::memcpy(d.name, info.name.data(), n);
	/* BufferDescriptorInfo.aidl requires defensive NUL-termination. */
	d.name[sizeof(d.name) - 1U] = '\0';
	d.width = info.width;
	d.height = info.height;
	d.layers = info.layerCount;
	d.format = static_cast<uint32_t>(info.format);
	d.usage = static_cast<uint64_t>(info.usage);
	d.reserved_size = info.reservedSize;
	d.extra_option_count = info.additionalOptions.size();
	return d;
}

AllocationError map_error(int err)
{
	switch (err) {
	case NX2G_ERR_BAD_DESCRIPTOR:
	case NX2G_ERR_BAD_VALUE:
		return AllocationError::BAD_DESCRIPTOR;
	case NX2G_ERR_NO_RESOURCES:
		return AllocationError::NO_RESOURCES;
	default:
		return AllocationError::UNSUPPORTED;
	}
}

class Nx2Allocator final : public BnAllocator {
public:
	ndk::ScopedAStatus allocate(const std::vector<uint8_t> & /*descriptor*/,
				    int32_t /*count*/,
				    AllocationResult * /*out_result*/) override
	{
		return ndk::ScopedAStatus::fromServiceSpecificError(
			static_cast<int32_t>(AllocationError::UNSUPPORTED));
	}

	ndk::ScopedAStatus allocate2(const BufferDescriptorInfo &descriptor,
				     int32_t count,
				     AllocationResult *out_result) override
	{
		if (!out_result || count <= 0) {
			return ndk::ScopedAStatus::fromServiceSpecificError(
				static_cast<int32_t>(AllocationError::BAD_DESCRIPTOR));
		}

		nx2g_desc d = to_nx2g_desc(descriptor);
		std::vector<nx2g_native_handle *> raw(static_cast<size_t>(count), nullptr);
		uint32_t stride = 0;

		int err = nx2g_alloc(&d, static_cast<uint32_t>(count), raw.data(), &stride);
		if (err != NX2G_OK) {
			return ndk::ScopedAStatus::fromServiceSpecificError(
				static_cast<int32_t>(map_error(err)));
		}

		out_result->stride = static_cast<int32_t>(stride);
		out_result->buffers.clear();
		out_result->buffers.reserve(static_cast<size_t>(count));

		for (int32_t i = 0; i < count; i++) {
			auto *nh = reinterpret_cast<const native_handle_t *>(raw[i]);
			/* makeToAidl transfers FD ownership to ScopedFileDescriptor; only
			 * free the raw struct wrapper afterwards. */
			out_result->buffers.push_back(android::makeToAidl(nh));
			std::free(raw[i]);
			raw[i] = nullptr;
		}
		return ndk::ScopedAStatus::ok();
	}

	ndk::ScopedAStatus isSupported(const BufferDescriptorInfo &descriptor,
				       bool *out_supported) override
	{
		if (!out_supported)
			return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
		nx2g_desc d = to_nx2g_desc(descriptor);
		*out_supported = nx2g_is_supported(&d);
		return ndk::ScopedAStatus::ok();
	}

	ndk::ScopedAStatus getIMapperLibrarySuffix(std::string *out_suffix) override
	{
		if (!out_suffix)
			return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
		*out_suffix = "nx2";
		return ndk::ScopedAStatus::ok();
	}

	ndk::ScopedAStatus isMultiViewSupported(
		const std::vector<BufferDescriptorInfo> & /*descriptors*/,
		int32_t /*base_view_index*/, bool *out_supported) override
	{
		if (!out_supported)
			return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
		*out_supported = false;
		return ndk::ScopedAStatus::ok();
	}

	ndk::ScopedAStatus allocateMultiView(
		const std::vector<BufferDescriptorInfo> & /*descriptors*/,
		int32_t /*base_view_index*/,
		AllocationResult * /*out_result*/) override
	{
		return ndk::ScopedAStatus::fromServiceSpecificError(
			static_cast<int32_t>(AllocationError::UNSUPPORTED));
	}
};

} // namespace

int main()
{
	/* Keep thread pool small to stay well within Horizon's 128-thread budget. */
	ABinderProcess_setThreadPoolMaxThreadCount(4);
	ABinderProcess_startThreadPool();

	auto service = ndk::SharedRefBase::make<Nx2Allocator>();
	const std::string instance = std::string(Nx2Allocator::descriptor) + "/default";
	binder_status_t st = AServiceManager_addService(service->asBinder().get(), instance.c_str());
	if (st != STATUS_OK) {
		ALOGE("Failed to register %s: %d", instance.c_str(), static_cast<int>(st));
		return 1;
	}

	ALOGI("Registered %s", instance.c_str());
	ABinderProcess_joinThreadPool();
	return 0;
}
