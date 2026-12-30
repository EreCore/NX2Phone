/* SPDX-License-Identifier: GPL-2.0-or-later
 * AIDL IComposer / IComposerClient (V5) service wrapping guest/composer/core.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#define LOG_TAG "nx2.composer"

#include <aidl/android/hardware/graphics/common/BlendMode.h>
#include <aidl/android/hardware/graphics/common/Dataspace.h>
#include <aidl/android/hardware/graphics/common/DisplayHotplugEvent.h>
#include <aidl/android/hardware/graphics/common/PixelFormat.h>
#include <aidl/android/hardware/graphics/common/Transform.h>
#include <aidl/android/hardware/graphics/composer3/BnComposer.h>
#include <aidl/android/hardware/graphics/composer3/BnComposerClient.h>
#include <android/hardware/graphics/composer3/ComposerServiceWriter.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <log/log.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "../core/nx2_composer.h"

namespace {

using ::aidl::android::hardware::common::NativeHandle;
using ::aidl::android::hardware::drm::HdcpLevels;
using ::aidl::android::hardware::graphics::common::BlendMode;
using ::aidl::android::hardware::graphics::common::Dataspace;
using ::aidl::android::hardware::graphics::common::DisplayDecorationSupport;
using ::aidl::android::hardware::graphics::common::DisplayHotplugEvent;
using ::aidl::android::hardware::graphics::common::Hdr;
using ::aidl::android::hardware::graphics::common::HdrConversionCapability;
using ::aidl::android::hardware::graphics::common::HdrConversionStrategy;
using ::aidl::android::hardware::graphics::common::PixelFormat;
using ::aidl::android::hardware::graphics::common::Transform;
namespace c3 = ::aidl::android::hardware::graphics::composer3;

static_assert(static_cast<int32_t>(c3::IComposerClient::EX_BAD_CONFIG) == NX2C_ERR_BAD_CONFIG, "EX_BAD_CONFIG");
static_assert(static_cast<int32_t>(c3::IComposerClient::EX_BAD_DISPLAY) == NX2C_ERR_BAD_DISPLAY, "EX_BAD_DISPLAY");
static_assert(static_cast<int32_t>(c3::IComposerClient::EX_BAD_LAYER) == NX2C_ERR_BAD_LAYER, "EX_BAD_LAYER");
static_assert(static_cast<int32_t>(c3::IComposerClient::EX_BAD_PARAMETER) == NX2C_ERR_BAD_PARAMETER, "EX_BAD_PARAMETER");
static_assert(static_cast<int32_t>(c3::IComposerClient::EX_NO_RESOURCES) == NX2C_ERR_NO_RESOURCES, "EX_NO_RESOURCES");
static_assert(static_cast<int32_t>(c3::IComposerClient::EX_NOT_VALIDATED) == NX2C_ERR_NOT_VALIDATED, "EX_NOT_VALIDATED");
static_assert(static_cast<int32_t>(c3::IComposerClient::EX_UNSUPPORTED) == NX2C_ERR_UNSUPPORTED, "EX_UNSUPPORTED");
static_assert(static_cast<int32_t>(c3::Composition::CLIENT) == NX2C_COMP_CLIENT, "Composition::CLIENT");
static_assert(static_cast<int32_t>(c3::Composition::DEVICE) == NX2C_COMP_DEVICE, "Composition::DEVICE");
static_assert(static_cast<int32_t>(c3::PowerMode::OFF) == NX2C_POWER_OFF, "PowerMode::OFF");
static_assert(static_cast<int32_t>(c3::PowerMode::ON) == NX2C_POWER_ON, "PowerMode::ON");
static_assert(static_cast<int32_t>(c3::OutputType::SDR) == NX2C_OUTPUT_SDR, "OutputType::SDR");
static_assert(static_cast<int32_t>(c3::PresentOrValidate::Result::Validated) == NX2C_POV_VALIDATED, "POV Validated");
static_assert(static_cast<int32_t>(c3::PresentOrValidate::Result::Presented) == NX2C_POV_PRESENTED, "POV Presented");
static_assert(static_cast<int32_t>(BlendMode::NONE) == NX2C_BLEND_NONE, "BlendMode::NONE");
static_assert(static_cast<int32_t>(Transform::NONE) == NX2C_TRANSFORM_NONE, "Transform::NONE");

ndk::ScopedAStatus to_status(int err)
{
	if (err == NX2C_OK)
		return ndk::ScopedAStatus::ok();
	return ndk::ScopedAStatus::fromServiceSpecificError(err);
}

int is_non_identity_4x4(const std::vector<float> &m)
{
	static const float id[16] = {
		1.0f, 0.0f, 0.0f, 0.0f,
		0.0f, 1.0f, 0.0f, 0.0f,
		0.0f, 0.0f, 1.0f, 0.0f,
		0.0f, 0.0f, 0.0f, 1.0f,
	};
	if (m.size() != 16)
		return 1;
	for (size_t i = 0; i < 16; i++) {
		if (std::fabs(m[i] - id[i]) > 1e-4f)
			return 1;
	}
	return 0;
}

void fill_buffer_update(const c3::Buffer &src, nx2c_buffer_update *dst)
{
	dst->present = 1;
	dst->slot = src.slot;
	if (src.handle.has_value()) {
		dst->has_handle = 1;
		dst->buf_fd = src.handle->fds.empty() ? -1 : src.handle->fds[0].get();
	}
	dst->acquire_fence = src.fence.get();
}

class Nx2ComposerClient final : public c3::BnComposerClient {
public:
	Nx2ComposerClient() : core_(nx2c_create(nullptr)) {}
	~Nx2ComposerClient() override
	{
		if (core_) {
			nx2c_destroy(core_);
			core_ = nullptr;
		}
	}

	bool is_ready() const { return core_ != nullptr; }

	std::string dump_text() const
	{
		char buf[512];
		if (!core_)
			return "NX2Phone Composer (uninitialized)\n";
		nx2c_dump(core_, buf, sizeof(buf));
		return std::string(buf);
	}

	ndk::ScopedAStatus createLayer(int64_t display, int32_t bufferSlotCount, int64_t *out_layer) override
	{
		if (!out_layer)
			return to_status(NX2C_ERR_BAD_PARAMETER);
		return to_status(nx2c_create_layer(core_, display, bufferSlotCount, out_layer));
	}

	ndk::ScopedAStatus createVirtualDisplay(int32_t /*w*/, int32_t /*h*/, PixelFormat /*fmt*/,
						int32_t /*slots*/, c3::VirtualDisplay * /*out*/) override
	{
		return to_status(NX2C_ERR_UNSUPPORTED);
	}

	ndk::ScopedAStatus destroyLayer(int64_t display, int64_t layer) override
	{
		return to_status(nx2c_destroy_layer(core_, display, layer));
	}

	ndk::ScopedAStatus destroyVirtualDisplay(int64_t /*display*/) override
	{
		return to_status(NX2C_ERR_BAD_DISPLAY);
	}

	ndk::ScopedAStatus executeCommands(const std::vector<c3::DisplayCommand> &commands,
					   std::vector<c3::CommandResultPayload> *out_results) override
	{
		if (!out_results)
			return to_status(NX2C_ERR_BAD_PARAMETER);
		out_results->clear();
		c3::impl::ComposerServiceWriter writer;

		for (size_t ci = 0; ci < commands.size(); ci++) {
			const auto &d = commands[ci];
			std::vector<nx2c_layer_cmd> layers(d.layers.size());
			std::vector<std::vector<int32_t>> clear_lists(d.layers.size());

			for (size_t li = 0; li < d.layers.size(); li++) {
				const auto &sl = d.layers[li];
				nx2c_layer_cmd &dl = layers[li];
				dl = nx2c_layer_cmd{};
				dl.layer = sl.layer;
				dl.lifecycle_op = static_cast<int32_t>(sl.layerLifecycleBatchCommandType);
				dl.new_slot_count = sl.newBufferSlotCount;
				dl.buffer.buf_fd = -1;
				dl.buffer.acquire_fence = -1;

				if (sl.composition.has_value()) {
					dl.has_composition = 1;
					dl.composition = static_cast<int32_t>(sl.composition->composition);
				}
				if (sl.displayFrame.has_value()) {
					dl.has_display_frame = 1;
					dl.display_frame = { sl.displayFrame->left, sl.displayFrame->top,
							     sl.displayFrame->right, sl.displayFrame->bottom };
				}
				if (sl.sourceCrop.has_value()) {
					dl.has_source_crop = 1;
					dl.source_crop = { sl.sourceCrop->left, sl.sourceCrop->top,
							   sl.sourceCrop->right, sl.sourceCrop->bottom };
				}
				if (sl.transform.has_value()) {
					dl.has_transform = 1;
					dl.transform = static_cast<int32_t>(sl.transform->transform);
				}
				if (sl.blendMode.has_value()) {
					dl.has_blend_mode = 1;
					dl.blend_mode = static_cast<int32_t>(sl.blendMode->blendMode);
				}
				if (sl.planeAlpha.has_value()) {
					dl.has_plane_alpha = 1;
					dl.plane_alpha = sl.planeAlpha->alpha;
				}
				if (sl.z.has_value()) {
					dl.has_z_order = 1;
					dl.z_order = sl.z->z;
				}
				if (sl.dataspace.has_value()) {
					dl.has_dataspace = 1;
					dl.dataspace = static_cast<int32_t>(sl.dataspace->dataspace);
				}
				if (sl.colorTransform.has_value()) {
					dl.has_color_transform = 1;
					dl.color_transform_non_identity = is_non_identity_4x4(*sl.colorTransform);
				}
				if (sl.buffer.has_value())
					fill_buffer_update(*sl.buffer, &dl.buffer);
				if (sl.bufferSlotsToClear.has_value() && !sl.bufferSlotsToClear->empty()) {
					clear_lists[li] = *sl.bufferSlotsToClear;
					dl.slots_to_clear = clear_lists[li].data();
					dl.slots_to_clear_count = clear_lists[li].size();
				}
			}

			nx2c_display_cmd dc{};
			dc.display = d.display;
			dc.layers = layers.data();
			dc.layer_count = layers.size();
			dc.client_target.buf_fd = -1;
			dc.client_target.acquire_fence = -1;
			if (d.colorTransformMatrix.has_value()) {
				dc.has_color_transform = 1;
				dc.color_transform_non_identity = is_non_identity_4x4(*d.colorTransformMatrix);
			}
			if (d.clientTarget.has_value()) {
				fill_buffer_update(d.clientTarget->buffer, &dc.client_target);
				dc.client_target_dataspace = static_cast<int32_t>(d.clientTarget->dataspace);
			}
			if (d.brightness.has_value()) {
				dc.has_brightness = 1;
				dc.brightness = d.brightness->brightness;
			}
			if (d.expectedPresentTime.has_value()) {
				dc.has_expected_present_time = 1;
				dc.expected_present_ns = d.expectedPresentTime->timestampNanos;
			}
			dc.has_frame_interval = d.frameIntervalNs > 0;
			dc.frame_interval_ns = d.frameIntervalNs;
			dc.do_validate = d.validateDisplay ? 1 : 0;
			dc.do_accept_changes = d.acceptDisplayChanges ? 1 : 0;
			dc.do_present = d.presentDisplay ? 1 : 0;
			dc.do_present_or_validate = d.presentOrValidateDisplay ? 1 : 0;

			nx2c_exec_result res{};
			int rc = nx2c_execute_command(core_, &dc, &res);
			if (rc != NX2C_OK) {
				writer.setError(static_cast<int32_t>(ci), rc);
				nx2c_free_exec_result(&res);
				continue;
			}

			if (res.pov_valid) {
				writer.setPresentOrValidateResult(
					d.display, static_cast<c3::PresentOrValidate::Result>(res.pov_result));
			}
			if (res.has_changed && res.changed_count > 0) {
				std::vector<int64_t> lids(res.changed_count);
				std::vector<c3::Composition> types(res.changed_count);
				for (size_t k = 0; k < res.changed_count; k++) {
					lids[k] = res.changed[k].layer;
					types[k] = static_cast<c3::Composition>(res.changed[k].composition);
				}
				writer.setChangedCompositionTypes(d.display, lids, types);
			}
			if (res.present_fence_fd >= 0) {
				writer.setPresentFence(d.display, ndk::ScopedFileDescriptor(res.present_fence_fd));
				res.present_fence_fd = -1;
			}
			if (res.release_count > 0) {
				std::vector<int64_t> lids(res.release_count);
				std::vector<ndk::ScopedFileDescriptor> fds;
				fds.reserve(res.release_count);
				for (size_t k = 0; k < res.release_count; k++) {
					lids[k] = res.releases[k].layer;
					fds.emplace_back(res.releases[k].fence_fd);
					res.releases[k].fence_fd = -1;
				}
				writer.setReleaseFences(d.display, lids, std::move(fds));
			}
			nx2c_free_exec_result(&res);
		}

		*out_results = writer.getPendingCommandResults();
		return ndk::ScopedAStatus::ok();
	}

	ndk::ScopedAStatus getActiveConfig(int64_t display, int32_t *out_config) override
	{
		return to_status(nx2c_get_active_config(core_, display, out_config));
	}

	ndk::ScopedAStatus getColorModes(int64_t display, std::vector<c3::ColorMode> *out) override
	{
		if (!out)
			return to_status(NX2C_ERR_BAD_PARAMETER);
		int32_t buf[4];
		size_t n = 0;
		int rc = nx2c_get_color_modes(core_, display, buf, 4, &n);
		if (rc != NX2C_OK)
			return to_status(rc);
		out->clear();
		for (size_t i = 0; i < n; i++)
			out->push_back(static_cast<c3::ColorMode>(buf[i]));
		return ndk::ScopedAStatus::ok();
	}

	ndk::ScopedAStatus getDataspaceSaturationMatrix(Dataspace dataspace,
							std::vector<float> *out) override
	{
		if (!out)
			return to_status(NX2C_ERR_BAD_PARAMETER);
		if (dataspace != Dataspace::SRGB_LINEAR)
			return to_status(NX2C_ERR_BAD_PARAMETER);
		*out = {
			1.0f, 0.0f, 0.0f, 0.0f,
			0.0f, 1.0f, 0.0f, 0.0f,
			0.0f, 0.0f, 1.0f, 0.0f,
			0.0f, 0.0f, 0.0f, 1.0f,
		};
		return ndk::ScopedAStatus::ok();
	}

	ndk::ScopedAStatus getDisplayAttribute(int64_t display, int32_t config,
					       c3::DisplayAttribute attr, int32_t *out) override
	{
		return to_status(nx2c_get_display_attribute(core_, display, config,
							    static_cast<int32_t>(attr), out));
	}

	ndk::ScopedAStatus getDisplayCapabilities(int64_t display,
						  std::vector<c3::DisplayCapability> *out) override
	{
		if (!out)
			return to_status(NX2C_ERR_BAD_PARAMETER);
		int32_t buf[8];
		size_t n = 0;
		int rc = nx2c_get_display_capabilities(core_, display, buf, 8, &n);
		if (rc != NX2C_OK)
			return to_status(rc);
		out->clear();
		for (size_t i = 0; i < n; i++)
			out->push_back(static_cast<c3::DisplayCapability>(buf[i]));
		return ndk::ScopedAStatus::ok();
	}

	ndk::ScopedAStatus getDisplayConfigs(int64_t display, std::vector<int32_t> *out) override
	{
		if (!out)
			return to_status(NX2C_ERR_BAD_PARAMETER);
		int32_t buf[4];
		size_t n = 0;
		int rc = nx2c_get_display_configs(core_, display, buf, 4, &n);
		if (rc != NX2C_OK)
			return to_status(rc);
		out->assign(buf, buf + n);
		return ndk::ScopedAStatus::ok();
	}

	ndk::ScopedAStatus getDisplayConfigurations(int64_t display, int32_t /*max_interval*/,
						    std::vector<c3::DisplayConfiguration> *out) override
	{
		if (!out)
			return to_status(NX2C_ERR_BAD_PARAMETER);
		nx2c_display_config cfg{};
		size_t n = 0;
		int rc = nx2c_get_display_configurations(core_, display, &cfg, 1, &n);
		if (rc != NX2C_OK)
			return to_status(rc);
		out->clear();
		if (n > 0) {
			c3::DisplayConfiguration dcfg;
			dcfg.configId = cfg.config_id;
			dcfg.width = cfg.width;
			dcfg.height = cfg.height;
			dcfg.dpi = c3::DisplayConfiguration::Dpi{ cfg.dpi_x, cfg.dpi_y };
			dcfg.configGroup = cfg.config_group;
			dcfg.vsyncPeriod = cfg.vsync_period_ns;
			dcfg.hdrOutputType = static_cast<c3::OutputType>(cfg.hdr_output_type);
			out->push_back(std::move(dcfg));
		}
		return ndk::ScopedAStatus::ok();
	}

	ndk::ScopedAStatus getDisplayConnectionType(int64_t display,
						    c3::DisplayConnectionType *out) override
	{
		int32_t t = 0;
		int rc = nx2c_get_display_connection_type(core_, display, &t);
		if (rc != NX2C_OK || !out)
			return to_status(rc != NX2C_OK ? rc : NX2C_ERR_BAD_PARAMETER);
		*out = static_cast<c3::DisplayConnectionType>(t);
		return ndk::ScopedAStatus::ok();
	}

	ndk::ScopedAStatus getDisplayIdentificationData(int64_t display,
						        c3::DisplayIdentification * /*out*/) override
	{
		return to_status(display == NX2C_PRIMARY_DISPLAY ? NX2C_ERR_UNSUPPORTED : NX2C_ERR_BAD_DISPLAY);
	}

	ndk::ScopedAStatus getDisplayName(int64_t display, std::string *out) override
	{
		if (!out)
			return to_status(NX2C_ERR_BAD_PARAMETER);
		char buf[128];
		int rc = nx2c_get_display_name(core_, display, buf, sizeof(buf));
		if (rc != NX2C_OK)
			return to_status(rc);
		*out = buf;
		return ndk::ScopedAStatus::ok();
	}

	ndk::ScopedAStatus getDisplayVsyncPeriod(int64_t display, int32_t *out) override
	{
		return to_status(nx2c_get_display_vsync_period(core_, display, out));
	}

	ndk::ScopedAStatus getDisplayedContentSample(int64_t display, int64_t /*max*/,
						     int64_t /*ts*/, c3::DisplayContentSample * /*out*/) override
	{
		return to_status(display == NX2C_PRIMARY_DISPLAY ? NX2C_ERR_UNSUPPORTED : NX2C_ERR_BAD_DISPLAY);
	}

	ndk::ScopedAStatus getDisplayedContentSamplingAttributes(
		int64_t display, c3::DisplayContentSamplingAttributes * /*out*/) override
	{
		return to_status(display == NX2C_PRIMARY_DISPLAY ? NX2C_ERR_UNSUPPORTED : NX2C_ERR_BAD_DISPLAY);
	}

	ndk::ScopedAStatus getDisplayPhysicalOrientation(int64_t display, Transform *out) override
	{
		if (!out)
			return to_status(NX2C_ERR_BAD_PARAMETER);
		if (display != NX2C_PRIMARY_DISPLAY)
			return to_status(NX2C_ERR_BAD_DISPLAY);
		*out = Transform::NONE;
		return ndk::ScopedAStatus::ok();
	}

	ndk::ScopedAStatus getHdrCapabilities(int64_t display, c3::HdrCapabilities *out) override
	{
		if (!out)
			return to_status(NX2C_ERR_BAD_PARAMETER);
		if (display != NX2C_PRIMARY_DISPLAY)
			return to_status(NX2C_ERR_BAD_DISPLAY);
		*out = c3::HdrCapabilities{};
		return ndk::ScopedAStatus::ok();
	}

	ndk::ScopedAStatus getMaxVirtualDisplayCount(int32_t *out) override
	{
		return to_status(nx2c_get_max_virtual_display_count(core_, out));
	}

	ndk::ScopedAStatus getPerFrameMetadataKeys(
		int64_t display, std::vector<c3::PerFrameMetadataKey> * /*out*/) override
	{
		return to_status(display == NX2C_PRIMARY_DISPLAY ? NX2C_ERR_UNSUPPORTED : NX2C_ERR_BAD_DISPLAY);
	}

	ndk::ScopedAStatus getReadbackBufferAttributes(
		int64_t display, c3::ReadbackBufferAttributes * /*out*/) override
	{
		return to_status(display == NX2C_PRIMARY_DISPLAY ? NX2C_ERR_UNSUPPORTED : NX2C_ERR_BAD_DISPLAY);
	}

	ndk::ScopedAStatus getReadbackBufferFence(
		int64_t display, ndk::ScopedFileDescriptor * /*out*/) override
	{
		return to_status(display == NX2C_PRIMARY_DISPLAY ? NX2C_ERR_UNSUPPORTED : NX2C_ERR_BAD_DISPLAY);
	}

	ndk::ScopedAStatus getRenderIntents(int64_t display, c3::ColorMode mode,
					    std::vector<c3::RenderIntent> *out) override
	{
		if (!out)
			return to_status(NX2C_ERR_BAD_PARAMETER);
		int32_t buf[4];
		size_t n = 0;
		int rc = nx2c_get_render_intents(core_, display, static_cast<int32_t>(mode), buf, 4, &n);
		if (rc != NX2C_OK)
			return to_status(rc);
		out->clear();
		for (size_t i = 0; i < n; i++)
			out->push_back(static_cast<c3::RenderIntent>(buf[i]));
		return ndk::ScopedAStatus::ok();
	}

	ndk::ScopedAStatus getSupportedContentTypes(int64_t display,
						    std::vector<c3::ContentType> *out) override
	{
		if (!out)
			return to_status(NX2C_ERR_BAD_PARAMETER);
		if (display != NX2C_PRIMARY_DISPLAY)
			return to_status(NX2C_ERR_BAD_DISPLAY);
		out->clear();
		return ndk::ScopedAStatus::ok();
	}

	ndk::ScopedAStatus getDisplayDecorationSupport(
		int64_t display, std::optional<DisplayDecorationSupport> *out) override
	{
		if (!out)
			return to_status(NX2C_ERR_BAD_PARAMETER);
		if (display != NX2C_PRIMARY_DISPLAY)
			return to_status(NX2C_ERR_BAD_DISPLAY);
		out->reset();
		return ndk::ScopedAStatus::ok();
	}

	ndk::ScopedAStatus registerCallback(const std::shared_ptr<c3::IComposerCallback> &cb) override
	{
		if (!cb)
			return to_status(NX2C_ERR_BAD_PARAMETER);
		{
			std::lock_guard<std::mutex> lk(cb_mtx_);
			aidl_cb_ = cb;
		}
		nx2c_callbacks cbs{};
		cbs.user = this;
		cbs.on_hotplug = [](void *u, int64_t disp, int conn) {
			static_cast<Nx2ComposerClient *>(u)->emit_hotplug(disp, conn != 0);
		};
		cbs.on_refresh = [](void *u, int64_t disp) {
			static_cast<Nx2ComposerClient *>(u)->emit_refresh(disp);
		};
		cbs.on_vsync = [](void *u, int64_t disp, int64_t ts, int32_t per) {
			static_cast<Nx2ComposerClient *>(u)->emit_vsync(disp, ts, per);
		};
		return to_status(nx2c_register_callback(core_, &cbs));
	}

	ndk::ScopedAStatus setActiveConfig(int64_t display, int32_t config) override
	{
		return to_status(nx2c_set_active_config(core_, display, config));
	}

	ndk::ScopedAStatus setActiveConfigWithConstraints(
		int64_t display, int32_t config,
		const c3::VsyncPeriodChangeConstraints &constraints,
		c3::VsyncPeriodChangeTimeline *out) override
	{
		if (display != NX2C_PRIMARY_DISPLAY)
			return to_status(NX2C_ERR_BAD_DISPLAY);
		if (config != NX2C_CONFIG_ID)
			return to_status(NX2C_ERR_BAD_CONFIG);
		if (out) {
			out->newVsyncAppliedTimeNanos = constraints.desiredTimeNanos;
			out->refreshRequired = false;
			out->refreshTimeNanos = 0;
		}
		return ndk::ScopedAStatus::ok();
	}

	ndk::ScopedAStatus setBootDisplayConfig(int64_t display, int32_t /*config*/) override
	{
		return to_status(display == NX2C_PRIMARY_DISPLAY ? NX2C_ERR_UNSUPPORTED : NX2C_ERR_BAD_DISPLAY);
	}

	ndk::ScopedAStatus clearBootDisplayConfig(int64_t display) override
	{
		return to_status(display == NX2C_PRIMARY_DISPLAY ? NX2C_ERR_UNSUPPORTED : NX2C_ERR_BAD_DISPLAY);
	}

	ndk::ScopedAStatus getPreferredBootDisplayConfig(int64_t display, int32_t * /*out*/) override
	{
		return to_status(display == NX2C_PRIMARY_DISPLAY ? NX2C_ERR_UNSUPPORTED : NX2C_ERR_BAD_DISPLAY);
	}

	ndk::ScopedAStatus setAutoLowLatencyMode(int64_t display, bool /*on*/) override
	{
		return to_status(display == NX2C_PRIMARY_DISPLAY ? NX2C_ERR_UNSUPPORTED : NX2C_ERR_BAD_DISPLAY);
	}

	ndk::ScopedAStatus setClientTargetSlotCount(int64_t display, int32_t count) override
	{
		return to_status(nx2c_set_client_target_slot_count(core_, display, count));
	}

	ndk::ScopedAStatus setColorMode(int64_t display, c3::ColorMode mode,
					c3::RenderIntent intent) override
	{
		return to_status(nx2c_set_color_mode(core_, display, static_cast<int32_t>(mode),
						     static_cast<int32_t>(intent)));
	}

	ndk::ScopedAStatus setContentType(int64_t display, c3::ContentType type) override
	{
		if (display != NX2C_PRIMARY_DISPLAY)
			return to_status(NX2C_ERR_BAD_DISPLAY);
		return type == c3::ContentType::NONE ? ndk::ScopedAStatus::ok() : to_status(NX2C_ERR_UNSUPPORTED);
	}

	ndk::ScopedAStatus setDisplayedContentSamplingEnabled(
		int64_t display, bool /*en*/, c3::FormatColorComponent /*mask*/, int64_t /*max*/) override
	{
		return to_status(display == NX2C_PRIMARY_DISPLAY ? NX2C_ERR_UNSUPPORTED : NX2C_ERR_BAD_DISPLAY);
	}

	ndk::ScopedAStatus setPowerMode(int64_t display, c3::PowerMode mode) override
	{
		return to_status(nx2c_set_power_mode(core_, display, static_cast<int32_t>(mode)));
	}

	ndk::ScopedAStatus setReadbackBuffer(int64_t display, const NativeHandle & /*buf*/,
					     const ndk::ScopedFileDescriptor & /*fence*/) override
	{
		return to_status(display == NX2C_PRIMARY_DISPLAY ? NX2C_ERR_UNSUPPORTED : NX2C_ERR_BAD_DISPLAY);
	}

	ndk::ScopedAStatus setVsyncEnabled(int64_t display, bool enabled) override
	{
		return to_status(nx2c_set_vsync_enabled(core_, display, enabled ? 1 : 0));
	}

	ndk::ScopedAStatus setIdleTimerEnabled(int64_t display, int32_t /*timeout*/) override
	{
		return to_status(display == NX2C_PRIMARY_DISPLAY ? NX2C_ERR_UNSUPPORTED : NX2C_ERR_BAD_DISPLAY);
	}

	ndk::ScopedAStatus getOverlaySupport(c3::OverlayProperties *out) override
	{
		if (!out)
			return to_status(NX2C_ERR_BAD_PARAMETER);
		*out = c3::OverlayProperties{};
		return to_status(NX2C_ERR_UNSUPPORTED);
	}

	ndk::ScopedAStatus getHdrConversionCapabilities(
		std::vector<HdrConversionCapability> * /*out*/) override
	{
		return to_status(NX2C_ERR_UNSUPPORTED);
	}

	ndk::ScopedAStatus setHdrConversionStrategy(
		const HdrConversionStrategy & /*strategy*/, Hdr * /*out*/) override
	{
		return to_status(NX2C_ERR_UNSUPPORTED);
	}

	ndk::ScopedAStatus setRefreshRateChangedCallbackDebugEnabled(
		int64_t /*display*/, bool /*enabled*/) override
	{
		return ndk::ScopedAStatus::ok();
	}

	ndk::ScopedAStatus notifyExpectedPresent(
		int64_t /*display*/, const c3::ClockMonotonicTimestamp & /*ts*/, int32_t /*iv*/) override
	{
		return ndk::ScopedAStatus::ok();
	}

	ndk::ScopedAStatus getMaxLayerPictureProfiles(int64_t display, int32_t *out) override
	{
		if (!out)
			return to_status(NX2C_ERR_BAD_PARAMETER);
		if (display != NX2C_PRIMARY_DISPLAY)
			return to_status(NX2C_ERR_BAD_DISPLAY);
		*out = 0;
		return ndk::ScopedAStatus::ok();
	}

	ndk::ScopedAStatus startHdcpNegotiation(int64_t /*display*/, const HdcpLevels & /*lvl*/) override
	{
		return ndk::ScopedAStatus::ok();
	}

	ndk::ScopedAStatus getLuts(int64_t display, const std::vector<c3::Buffer> & /*bufs*/,
				   std::vector<c3::Luts> *out) override
	{
		if (!out)
			return to_status(NX2C_ERR_BAD_PARAMETER);
		if (display != NX2C_PRIMARY_DISPLAY)
			return to_status(NX2C_ERR_BAD_DISPLAY);
		out->clear();
		return to_status(NX2C_ERR_UNSUPPORTED);
	}

	ndk::ScopedAStatus getDisplayKnownVsyncSample(int64_t display, c3::VsyncSample *out) override
	{
		if (!out)
			return to_status(NX2C_ERR_BAD_PARAMETER);
		nx2c_vsync_sample smp{};
		int rc = nx2c_get_known_vsync_sample(core_, display, &smp);
		if (rc != NX2C_OK)
			return to_status(rc);
		out->timestampNs = smp.timestamp_ns;
		out->vsyncPeriodNs = smp.period_ns;
		return ndk::ScopedAStatus::ok();
	}

private:
	void emit_hotplug(int64_t disp, bool conn)
	{
		std::shared_ptr<c3::IComposerCallback> cb;
		{
			std::lock_guard<std::mutex> lk(cb_mtx_);
			cb = aidl_cb_;
		}
		if (!cb)
			return;
		/* onHotplug() is deprecated since version 3 */
		auto st = cb->onHotplugEvent(disp, conn ? aidl::android::hardware::graphics::common::DisplayHotplugEvent::CONNECTED
						    : aidl::android::hardware::graphics::common::DisplayHotplugEvent::DISCONNECTED);
		if (!st.isOk())
			ALOGE("onHotplugEvent(%lld, %d): %s", (long long)disp, conn, st.getDescription().c_str());
	}

	void emit_refresh(int64_t disp)
	{
		std::shared_ptr<c3::IComposerCallback> cb;
		{
			std::lock_guard<std::mutex> lk(cb_mtx_);
			cb = aidl_cb_;
		}
		if (cb)
			(void)cb->onRefresh(disp);
	}

	void emit_vsync(int64_t disp, int64_t ts, int32_t period)
	{
		std::shared_ptr<c3::IComposerCallback> cb;
		{
			std::lock_guard<std::mutex> lk(cb_mtx_);
			cb = aidl_cb_;
		}
		if (cb)
			(void)cb->onVsync(disp, ts, period);
	}

	nx2c_composer *core_;
	std::mutex cb_mtx_;
	std::shared_ptr<c3::IComposerCallback> aidl_cb_;
};

class Nx2Composer final : public c3::BnComposer {
public:
	ndk::ScopedAStatus createClient(std::shared_ptr<c3::IComposerClient> *out_client) override
	{
		if (!out_client)
			return to_status(NX2C_ERR_NO_RESOURCES);
		auto client = ndk::SharedRefBase::make<Nx2ComposerClient>();
		if (!client || !client->is_ready())
			return to_status(NX2C_ERR_NO_RESOURCES);
		{
			std::lock_guard<std::mutex> lk(mtx_);
			last_client_ = client;
		}
		*out_client = client;
		return ndk::ScopedAStatus::ok();
	}

	ndk::ScopedAStatus getCapabilities(std::vector<c3::Capability> *out) override
	{
		if (!out)
			return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
		*out = { c3::Capability::LAYER_LIFECYCLE_BATCH_COMMAND };
		return ndk::ScopedAStatus::ok();
	}

	binder_status_t dump(int fd, const char ** /*args*/, uint32_t /*numArgs*/) override
	{
		std::string s = "NX2Phone Composer HAL\n";
		{
			std::lock_guard<std::mutex> lk(mtx_);
			if (auto c = last_client_.lock())
				s = c->dump_text();
		}
		if (fd >= 0)
			(void)write(fd, s.data(), s.size());
		return android::OK;
	}

private:
	std::mutex mtx_;
	std::weak_ptr<Nx2ComposerClient> last_client_;
};

} // namespace

int main()
{
	/* Keep binder threads compact within Horizon's thread budget. */
	ABinderProcess_setThreadPoolMaxThreadCount(4);
	ABinderProcess_startThreadPool();

	auto service = ndk::SharedRefBase::make<Nx2Composer>();
	const std::string instance = std::string(Nx2Composer::descriptor) + "/default";
	binder_status_t st = AServiceManager_addService(service->asBinder().get(), instance.c_str());
	if (st != STATUS_OK) {
		ALOGE("Failed to register %s: %d", instance.c_str(), static_cast<int>(st));
		return 1;
	}

	ALOGI("Registered %s", instance.c_str());
	ABinderProcess_joinThreadPool();
	return 0;
}
