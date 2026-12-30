/* SPDX-License-Identifier: GPL-2.0-or-later
 * NX2Phone's health HAL (android.hardware.health V5): BatteryService does
 * not start without one. It tells what the kernel knows from
 * /sys/class/power_supply. If the kernel knows nothing about a battery, neither
 * does it: no battery present, and the console running means it has power.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <dirent.h>
#include <mutex>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

#define LOG_TAG "nx2-hal"
#include <log/log.h>

#include <aidl/android/hardware/health/BnHealth.h>

#include "hal.h"

using namespace aidl::android::hardware::health;
using ndk::ScopedAStatus;

namespace {

const std::string SUPPLIES = "/sys/class/power_supply/";

std::string line(const std::string &path)
{
	char b[128] = "";
	FILE *f = fopen(path.c_str(), "re");
	if (!f)
		return "";
	if (!fgets(b, sizeof(b), f))
		b[0] = 0;
	fclose(f);
	std::string s = b;
	while (!s.empty() && (s.back() == '\n' || s.back() == ' '))
		s.pop_back();
	return s;
}

/* 0 when the kernel does not tell */
int number(const std::string &path, int divide = 1) { return static_cast<int>(strtol(line(path).c_str(), nullptr, 10) / divide); }

struct State {
	HealthInfo info;
	bool any = false;       /* the kernel has a power supply at all */
};

State look()
{
	State s;
	HealthInfo &i = s.info;
	i.batteryStatus = BatteryStatus::UNKNOWN;
	i.batteryHealth = BatteryHealth::UNKNOWN;
	i.batteryCapacityLevel = BatteryCapacityLevel::UNKNOWN;
	i.batteryChargeTimeToFullNowSeconds = HealthInfo::BATTERY_CHARGE_TIME_TO_FULL_NOW_SECONDS_UNSUPPORTED;
	i.chargingState = BatteryChargingState::INVALID;
	i.chargingPolicy = BatteryChargingPolicy::INVALID;
	if (DIR *d = opendir(SUPPLIES.c_str())) {
		while (const dirent *e = readdir(d)) {
			if (e->d_name[0] == '.')
				continue;
			const std::string p = SUPPLIES + e->d_name + "/", type = line(p + "type");
			s.any = true;
			if (type != "Battery") {
				if (number(p + "online"))
					(type == "Mains" ? i.chargerAcOnline : i.chargerUsbOnline) = true;
				continue;
			}
			const std::string st = line(p + "status");
			i.batteryPresent = number(p + "present");
			i.batteryLevel = std::clamp(number(p + "capacity"), 0, 100);
			i.batteryVoltageMillivolts = number(p + "voltage_now", 1000);
			i.batteryTemperatureTenthsCelsius = number(p + "temp");
			i.batteryCurrentMicroamps = number(p + "current_now");
			i.batteryCycleCount = number(p + "cycle_count");
			i.batteryTechnology = line(p + "technology");
			i.batteryStatus = st == "Charging" ? BatteryStatus::CHARGING : st == "Discharging" ? BatteryStatus::DISCHARGING :
				st == "Not charging" ? BatteryStatus::NOT_CHARGING : st == "Full" ? BatteryStatus::FULL : BatteryStatus::UNKNOWN;
			i.batteryHealth = line(p + "health") == "Good" ? BatteryHealth::GOOD : BatteryHealth::UNKNOWN;
		}
		closedir(d);
	}
	if (!s.any)
		i.chargerAcOnline = true;
	return s;
}

class Nx2Health : public BnHealth {
	std::mutex lock_;
	std::vector<std::shared_ptr<IHealthInfoCallback>> callbacks_;

	static ScopedAStatus no() { return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION); }

	/* one value of the battery, if there is one */
	static ScopedAStatus value(const char *file, int32_t *out)
	{
		const State s = look();
		if (!s.info.batteryPresent)
			return no();
		if (DIR *d = opendir(SUPPLIES.c_str())) {
			while (const dirent *e = readdir(d)) {
				const std::string p = SUPPLIES + e->d_name + "/";
				if (e->d_name[0] != '.' && line(p + "type") == "Battery" && !line(p + file).empty()) {
					*out = number(p + file);
					closedir(d);
					return ScopedAStatus::ok();
				}
			}
			closedir(d);
		}
		return no();
	}

public:
	ScopedAStatus registerCallback(const std::shared_ptr<IHealthInfoCallback> &cb) override
	{
		if (!cb)
			return ScopedAStatus::fromExceptionCode(EX_NULL_POINTER);
		{
			std::lock_guard g(lock_);
			callbacks_.push_back(cb);
		}
		return cb->healthInfoChanged(look().info).isOk() ? ScopedAStatus::ok()
			: ScopedAStatus::fromServiceSpecificError(IHealth::STATUS_CALLBACK_DIED);
	}
	ScopedAStatus unregisterCallback(const std::shared_ptr<IHealthInfoCallback> &cb) override
	{
		if (!cb)
			return ScopedAStatus::fromExceptionCode(EX_NULL_POINTER);
		std::lock_guard g(lock_);
		std::erase_if(callbacks_, [&](const auto &c) { return c->asBinder() == cb->asBinder(); });
		return ScopedAStatus::ok();
	}
	ScopedAStatus update() override
	{
		std::vector<std::shared_ptr<IHealthInfoCallback>> now;
		{
			std::lock_guard g(lock_);
			now = callbacks_;
		}
		const HealthInfo info = look().info;
		for (const auto &c : now)
			if (c->healthInfoChanged(info).getStatus() == STATUS_DEAD_OBJECT)
				(void)unregisterCallback(c);
		return ScopedAStatus::ok();
	}
	ScopedAStatus getChargeCounterUah(int32_t *o) override { return value("charge_counter", o); }
	ScopedAStatus getCurrentNowMicroamps(int32_t *o) override { return value("current_now", o); }
	ScopedAStatus getCurrentAverageMicroamps(int32_t *o) override { return value("current_avg", o); }
	ScopedAStatus getCapacity(int32_t *o) override { return value("capacity", o); }
	ScopedAStatus getEnergyCounterNwh(int64_t *) override { return no(); }
	ScopedAStatus getChargeStatus(BatteryStatus *o) override { *o = look().info.batteryStatus; return ScopedAStatus::ok(); }
	ScopedAStatus getStorageInfo(std::vector<StorageInfo> *) override { return no(); }
	ScopedAStatus getDiskStats(std::vector<DiskStats> *) override { return no(); }
	ScopedAStatus getHealthInfo(HealthInfo *o) override { *o = look().info; return ScopedAStatus::ok(); }
	ScopedAStatus setChargingPolicy(BatteryChargingPolicy) override { return no(); }
	ScopedAStatus getChargingPolicy(BatteryChargingPolicy *) override { return no(); }
	ScopedAStatus getBatteryHealthData(BatteryHealthData *) override { return no(); }
	ScopedAStatus getHingeInfo(std::vector<HingeInfo> *) override { return no(); }
};

} // namespace

std::shared_ptr<ndk::ICInterface> nx2_health()
{
	const State s = look();
	auto service = ndk::SharedRefBase::make<Nx2Health>();
	ALOGI("health: %s, battery %s", s.any ? "values from the kernel" : "the kernel has no power supply",
	      s.info.batteryPresent ? "present" : "unknown");
	if (s.any)      /* the kernel has values: tell the listeners about changes */
		std::thread([service] { for (;;) { sleep(30); (void)service->update(); } }).detach();
	return service;
}
