/* SPDX-License-Identifier: GPL-2.0-or-later
 * Deliver the console accelerometer and its debounced orientation to SensorService.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#define LOG_TAG "nx2-sensors"
#include "hal.h"
#include "nx2_pose.h"
#include <aidl/android/hardware/sensors/BnSensors.h>
#include <fmq/AidlMessageQueue.h>
#include <fmq/EventFlag.h>
#include <fcntl.h>
#include <unistd.h>
#include <algorithm>
#include <mutex>
#include <thread>
#include <condition_variable>
#include <log/log.h>

namespace {
using namespace aidl::android::hardware::sensors;
using namespace aidl::android::hardware::common::fmq;
using Flag = android::hardware::EventFlag;
using Status = ndk::ScopedAStatus;
using Payload = Event::EventPayload;
using Queue = android::AidlMessageQueue<Event, SynchronizedReadWrite>;
enum { ACC = 1, SIDE = 2 };

static int64_t now()
{
	timespec ts{};
	clock_gettime(CLOCK_BOOTTIME, &ts);
	return int64_t(ts.tv_sec) * 1000000000 + ts.tv_nsec;
}

class Motion final : public BnSensors {
	std::mutex mutex;
	std::condition_variable changed;
	std::unique_ptr<Queue> events;
	Flag *flag = nullptr;
	bool running = true, active[3]{};
	int last = -1;
	int64_t period = 32000000, next = 0;
	std::thread reader;

	static Status invalid() { return Status::fromExceptionCode(EX_ILLEGAL_ARGUMENT); }
	static Status unsupported() { return Status::fromExceptionCode(EX_UNSUPPORTED_OPERATION); }

	bool send(int handle, SensorType type, const Payload &payload)
	{
		Event e{};
		e.timestamp = now();
		e.sensorHandle = handle;
		e.sensorType = type;
		e.payload = payload;
		if (!flag || !events->write(&e, 1))
			return false;
		return flag->wake(EVENT_QUEUE_FLAG_BITS_READ_AND_PROCESS) == 0;
	}

	void sample()
	{
		int fd = -1;
		std::unique_lock lock(mutex);
		while (running) {
			if (!active[SIDE] && !active[ACC]) {
				changed.wait(lock);
				continue;
			}
			lock.unlock();
			if (fd < 0)
				fd = open(NX2_POSE, O_RDONLY | O_CLOEXEC);
			nx2_pose p{};
			bool good = fd >= 0 && pread(fd, &p, sizeof(p), 0) == sizeof(p);
			lock.lock();
			if (good && active[SIDE] && p.v.side >= 0 && p.v.side <= 3 && p.v.side != last) {
				Payload v;
				v.set<Payload::Tag::scalar>(float(p.v.side));
				if (send(SIDE, SensorType::DEVICE_ORIENTATION, v)) {
					last = p.v.side;
					ALOGI("Orientation %d", last);
				}
			}
			if (good && active[ACC] && now() >= next) {
				constexpr float g = -0.00980665f;
				Payload::Vec3 a{};
				a.x = g * p.v.x;
				a.y = g * p.v.y;
				a.z = g * p.v.z;
				a.status = SensorStatus::ACCURACY_HIGH;
				Payload v;
				v.set<Payload::Tag::vec3>(a);
				if (send(ACC, SensorType::ACCELEROMETER, v))
					next = now() + period - 2000000;
			}
			if (running)
				changed.wait_for(lock, std::chrono::milliseconds(fd < 0 ? 250 : 32));
		}
		if (fd >= 0)
			close(fd);
	}

public:
	Motion() : reader(&Motion::sample, this) {}
	~Motion() override
	{
		{
			std::lock_guard lock(mutex);
			running = false;
			changed.notify_one();
		}
		reader.join();
		if (flag)
			Flag::deleteEventFlag(&flag);
	}
	Status initialize(const MQDescriptor<Event, SynchronizedReadWrite> &queue,
			  const MQDescriptor<int32_t, SynchronizedReadWrite> &,
			  const std::shared_ptr<ISensorsCallback> &) override
	{
		std::lock_guard lock(mutex);
		active[SIDE] = active[ACC] = false;
		if (flag)
			Flag::deleteEventFlag(&flag);
		events = std::make_unique<Queue>(queue, true);
		if (!events->isValid() || Flag::createEventFlag(events->getEventFlagWord(), &flag))
			return invalid();
		return Status::ok();
	}
	Status getSensorsList(std::vector<SensorInfo> *out) override
	{
		SensorInfo a{};
		a.name = "NX2Phone acceleration";
		a.vendor = "NX2Phone";
		a.version = 1;
		a.power = 0.001f;   // Minimum valid estimate accepted by SensorService.
		a.sensorHandle = ACC;
		a.type = SensorType::ACCELEROMETER;
		a.typeAsString = "android.sensor.accelerometer";
		a.maxRange = 78.4532f;
		a.resolution = 0.00980665f;
		a.minDelayUs = 32000;
		a.maxDelayUs = 1000000;
		out->push_back(a);
		a.name = "NX2Phone orientation";
		a.sensorHandle = SIDE;
		a.type = SensorType::DEVICE_ORIENTATION;
		a.typeAsString = "android.sensor.device_orientation";
		a.minDelayUs = 0;
		a.maxDelayUs = 0;
		a.maxRange = 3;
		a.resolution = 1;
		a.flags = SensorInfo::SENSOR_FLAG_BITS_ON_CHANGE_MODE;
		out->push_back(a);
		return Status::ok();
	}
	Status activate(int32_t h, bool on) override
	{
		std::lock_guard lock(mutex);
		if ((h != ACC && h != SIDE) || !flag)
			return invalid();
		if (h == SIDE && !active[h])
			last = -1;
		if (h == ACC && !active[h])
			next = 0;
		active[h] = on;
		changed.notify_one();
		return Status::ok();
	}
	Status batch(int32_t h, int64_t rate, int64_t) override
	{
		std::lock_guard lock(mutex);
		if (h == ACC)
			period = std::clamp<int64_t>(rate, 32000000, 1000000000);
		return h == SIDE || h == ACC ? Status::ok() : invalid();
	}
	Status flush(int32_t h) override
	{
		std::lock_guard lock(mutex);
		if ((h != ACC && h != SIDE) || !active[h])
			return invalid();
		Payload::MetaData m{};
		m.what = Payload::MetaData::MetaDataEventType::META_DATA_FLUSH_COMPLETE;
		Payload v;
		v.set<Payload::Tag::meta>(m);
		return send(h, SensorType::META_DATA, v) ? Status::ok() : Status::fromServiceSpecificError(ERROR_NO_MEMORY);
	}
	Status setOperationMode(OperationMode mode) override { return mode == OperationMode::NORMAL ? Status::ok() : unsupported(); }
	Status registerDirectChannel(const SharedMemInfo &, int32_t *) override { return unsupported(); }
	Status unregisterDirectChannel(int32_t) override { return unsupported(); }
	Status configDirectReport(int32_t, int32_t, RateLevel, int32_t *) override { return unsupported(); }
	Status injectSensorData(const Event &) override { return unsupported(); }
};
}

std::shared_ptr<ndk::ICInterface> nx2_sensors()
{
	return ndk::SharedRefBase::make<Motion>();
}
