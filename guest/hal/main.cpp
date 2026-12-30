/* SPDX-License-Identifier: GPL-2.0-or-later
 * NX2Phone's small hardware services in one process, see hal.h.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include <string>

#define LOG_TAG "nx2-hal"
#include <log/log.h>

#include <aidl/android/hardware/audio/core/IConfig.h>
#include <aidl/android/hardware/audio/core/IModule.h>
#include <aidl/android/hardware/audio/effect/IFactory.h>
#include <aidl/android/hardware/health/IHealth.h>
#include <aidl/android/hardware/power/IPower.h>
#include <aidl/android/hardware/sensors/ISensors.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>

#include "hal.h"

int main()
{
	const struct {
		const char *name;
		std::shared_ptr<ndk::ICInterface> service;
	} all[] = {
		{ aidl::android::hardware::sensors::ISensors::descriptor, nx2_sensors() },
		{ aidl::android::hardware::health::IHealth::descriptor, nx2_health() },
		{ aidl::android::hardware::power::IPower::descriptor, nx2_power() },
		{ aidl::android::hardware::audio::core::IConfig::descriptor, nx2_audio_config() },
		{ aidl::android::hardware::audio::effect::IFactory::descriptor, nx2_audio_effects() },
		{ aidl::android::hardware::audio::core::IModule::descriptor, nx2_audio_module() },
	};
	int failed = 0;

	ABinderProcess_setThreadPoolMaxThreadCount(2);
	ABinderProcess_startThreadPool();
	for (const auto &a : all) {
		const std::string instance = std::string(a.name) + "/default";
		const binder_status_t st = AServiceManager_addService(a.service->asBinder().get(), instance.c_str());
		if (st != STATUS_OK) {
			ALOGE("Failed to register %s: %d", instance.c_str(), st);
			failed++;
		} else {
			ALOGI("Registered %s", instance.c_str());
		}
	}
	if (failed)
		return 1;
	ABinderProcess_joinThreadPool();
	return 0;
}
