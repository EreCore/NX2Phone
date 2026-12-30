/* SPDX-License-Identifier: GPL-2.0-or-later
 * NX2Phone's audio HAL (android.hardware.audio.core V4): one output, 48 kHz
 * stereo with 16 bits, to wherever Horizon sends the sound of the console
 * (television, speakers or headphones). No microphone, no effects.
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * audioserver sends commands through one queue and samples through another; a
 * thread for each stream takes them, plays them with the runtime's sound call
 * (host/include/nx2hw.h) and answers with its state and position.
 */
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cmath>
#include <ctime>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/resource.h>
#include <thread>
#include <unistd.h>
#include <vector>

#define LOG_TAG "nx2-hal"
#include <log/log.h>

#include <aidl/android/hardware/audio/core/BnConfig.h>
#include <aidl/android/hardware/audio/core/BnModule.h>
#include <aidl/android/hardware/audio/core/BnStreamCommon.h>
#include <aidl/android/hardware/audio/core/BnStreamOut.h>
#include <aidl/android/hardware/audio/effect/BnFactory.h>
#include <aidl/android/media/audio/common/AudioOutputFlags.h>
#include <fmq/AidlMessageQueue.h>

#include "../../host/include/nx2hw.h"
#include "hal.h"

/* What libfmq takes from libcutils and libutils, which programs of a vendor do not get. */
extern "C" int ashmem_create_region(const char *name, size_t size)
{
	const int fd = static_cast<int>(syscall(SYS_memfd_create, name ? name : "nx2-hal", 1u /* MFD_CLOEXEC */));
	if (fd >= 0 && ftruncate(fd, static_cast<off_t>(size))) {
		const int e = errno;
		close(fd);
		errno = e;
		return -1;
	}
	return fd;
}
extern "C" int ashmem_set_prot_region(int, int) { return 0; }
extern "C" int __android_log_error_write(int tag, const char *sub, int32_t, const char *, uint32_t)
{
	ALOGE("message queue: error %#x %s", tag, sub ? sub : "");
	return 0;
}

namespace android {
int64_t elapsedRealtimeNano()
{
	timespec t;
	clock_gettime(CLOCK_BOOTTIME, &t);
	return t.tv_sec * 1000000000LL + t.tv_nsec;
}
}

using namespace aidl::android::hardware::audio::core;
using namespace aidl::android::media::audio::common;
using aidl::android::hardware::audio::common::AudioOffloadMetadata;
using aidl::android::hardware::audio::common::SourceMetadata;
using aidl::android::hardware::audio::core::sounddose::ISoundDose;
using aidl::android::hardware::audio::effect::IEffect;
using aidl::android::hardware::common::fmq::MQDescriptor;
using aidl::android::hardware::common::fmq::SynchronizedReadWrite;
using android::AidlMessageQueue;
using ndk::ScopedAStatus;

namespace {

constexpr int32_t RATE = 48000, CHANNELS = 2, FRAME = CHANNELS * 2;
constexpr int32_t MIN_FRAMES = RATE / 50, LATENCY_MS = 40;      /* 20 ms; what the runtime keeps queued */
constexpr int32_t SPEAKER_PORT = 1, MIX_PORT = 2, FIRST_CONFIG = 10;

ScopedAStatus no() { return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION); }
ScopedAStatus bad() { return ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT); }
ScopedAStatus state() { return ScopedAStatus::fromExceptionCode(EX_ILLEGAL_STATE); }
ScopedAStatus ok() { return ScopedAStatus::ok(); }

int64_t now_ns()
{
	timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000000000LL + t.tv_nsec;
}

AudioFormatDescription pcm16()
{
	AudioFormatDescription f;
	f.type = AudioFormatType::PCM;
	f.pcm = PcmType::INT_16_BIT;
	return f;
}

AudioChannelLayout stereo() { return AudioChannelLayout::make<AudioChannelLayout::layoutMask>(AudioChannelLayout::LAYOUT_STEREO); }

/* ---- a stream ---- */
class Stream : public BnStreamCommon {
	using Command = StreamDescriptor::Command;
	using Reply = StreamDescriptor::Reply;
	using State = StreamDescriptor::State;
	template <typename T> using Queue = AidlMessageQueue<T, SynchronizedReadWrite>;

	Queue<Command> commands_{1, true};
	Queue<Reply> replies_{1, true};
	Queue<int8_t> data_;
	const int32_t end_;            /* only we know this number: the client cannot end the thread */
	std::vector<int8_t> buf_;
	std::thread worker_;
	std::mutex lock_;
	bool closed_ = false;
	std::function<void()> gone_;

	/* only the thread */
	State state_ = State::STANDBY;
	int64_t frames_ = 0, until_ = 0;
	bool told_ = false;

	/* Plays, and takes as long as that takes. The call itself waits when its
	 * buffers are full; without a sound device time passes all the same. */
	void play(size_t bytes)
	{
		const long r = syscall(NX2_SYS_AUDIO_WRITE, buf_.data(), bytes);
		if (r < 0 && !told_) {
			told_ = true;
			ALOGE("the console does not take sound: %ld (errno %d). What is played now is lost.", r, errno);
		} else if (r > 0) {
			told_ = false;
		}
		const int64_t n = static_cast<int64_t>(bytes / FRAME), t = now_ns();
		frames_ += n;
		until_ = std::max(until_, t) + n * 1000000000LL / RATE;
		const int64_t ahead = until_ - t - LATENCY_MS * 1000000LL;
		if (ahead > 0) {
			const timespec w = { ahead / 1000000000LL, ahead % 1000000000LL };
			nanosleep(&w, nullptr);
		}
	}

	bool burst(int32_t count, Reply *r)
	{
		if (count < 0 || state_ == State::STANDBY || state_ == State::ERROR)
			return false;
		const size_t n = std::min({ data_.availableToRead(), buf_.size(), static_cast<size_t>(count) }) / FRAME * FRAME;
		if (n && !data_.read(buf_.data(), n))
			return false;
		r->fmqByteCount = static_cast<int32_t>(n);
		if (state_ == State::PAUSED || state_ == State::DRAIN_PAUSED) {
			state_ = State::PAUSED;
			return true;
		}
		state_ = State::ACTIVE;
		if (n)
			play(n);
		return true;
	}

	bool one(const Command &c, Reply *r)
	{
		switch (c.getTag()) {
		case Command::Tag::getStatus:
			return true;
		case Command::Tag::start:
			if (state_ == State::STANDBY)
				state_ = State::IDLE;
			else if (state_ == State::PAUSED)
				state_ = State::ACTIVE;
			else if (state_ == State::DRAIN_PAUSED)
				state_ = State::IDLE;
			else
				return false;
			return true;
		case Command::Tag::burst:
			return burst(c.get<Command::Tag::burst>(), r);
		case Command::Tag::drain:
			/* what is queued plays by itself, there is nothing left to do here */
			if (state_ == State::PAUSED)
				state_ = State::DRAIN_PAUSED;
			else if (state_ == State::ACTIVE || state_ == State::IDLE)
				state_ = State::IDLE;
			else
				return false;
			return true;
		case Command::Tag::standby:
			if (state_ != State::IDLE)
				return false;
			state_ = State::STANDBY;
			return true;
		case Command::Tag::pause:
			if (state_ != State::ACTIVE)
				return false;
			state_ = State::PAUSED;
			return true;
		case Command::Tag::flush:
			if (state_ != State::PAUSED && state_ != State::DRAIN_PAUSED)
				return false;
			state_ = State::IDLE;
			return true;
		default:
			return false;
		}
	}

	void run()
	{
		setpriority(PRIO_PROCESS, 0, -16);      /* as audioserver's own threads */
		if (syscall(NX2_SYS_AUDIO_OPEN, RATE, CHANNELS))
			ALOGW("the console has no sound device open yet");
		for (;;) {
			Command c;
			Reply r;
			if (!commands_.readBlocking(&c, 1)) {
				ALOGE("the command queue broke");
				return;
			}
			if (c.getTag() == Command::Tag::halReservedExit && c.get<Command::Tag::halReservedExit>() == end_)
				return;
			r.status = one(c, &r) ? 0 : -EINVAL;
			r.observable.frames = r.hardware.frames = frames_;
			r.observable.timeNs = r.hardware.timeNs = now_ns();
			r.latencyMs = LATENCY_MS;
			r.state = state_;
			if (!replies_.writeBlocking(&r, 1)) {
				ALOGE("the reply queue broke");
				return;
			}
		}
	}

public:
	Stream(int32_t frames, std::function<void()> gone)
		: data_(static_cast<size_t>(frames) * FRAME), end_(static_cast<int32_t>(std::random_device()())),
		  buf_(static_cast<size_t>(frames) * FRAME), gone_(std::move(gone)) {}
	~Stream() override { (void)close(); }

	bool start()
	{
		if (!commands_.isValid() || !replies_.isValid() || !data_.isValid())
			return false;
		worker_ = std::thread([this] { run(); });
		return true;
	}
	void describe(StreamDescriptor *d, int32_t frames)
	{
		d->command = commands_.dupeDesc();
		d->reply = replies_.dupeDesc();
		d->frameSizeBytes = FRAME;
		d->bufferSizeFrames = frames;
		d->audio.set<StreamDescriptor::AudioBuffer::Tag::fmq>(data_.dupeDesc());
	}

	ScopedAStatus close() override
	{
		{
			std::lock_guard g(lock_);
			if (closed_)
				return state();
			closed_ = true;
		}
		if (worker_.joinable()) {
			const auto c = Command::make<Command::Tag::halReservedExit>(end_);
			if (commands_.writeBlocking(&c, 1))
				worker_.join();
			else
				worker_.detach();
		}
		if (gone_)
			gone_();
		return ok();
	}
	ScopedAStatus prepareToClose() override { return ok(); }
	ScopedAStatus updateHwAvSyncId(int32_t) override { return no(); }
	ScopedAStatus getVendorParameters(const std::vector<std::string> &ids, std::vector<VendorParameter> *) override { return ids.empty() ? ok() : bad(); }
	ScopedAStatus setVendorParameters(const std::vector<VendorParameter> &p, bool) override { return p.empty() ? ok() : bad(); }
	ScopedAStatus addEffect(const std::shared_ptr<IEffect> &) override { return no(); }
	ScopedAStatus removeEffect(const std::shared_ptr<IEffect> &) override { return no(); }
	ScopedAStatus createMmapBuffer(MmapBufferDescriptor *) override { return no(); }
};

class StreamOut : public BnStreamOut {
	std::shared_ptr<Stream> s_;

public:
	explicit StreamOut(std::shared_ptr<Stream> s) : s_(std::move(s)) {}
	~StreamOut() override { (void)s_->close(); }
	ScopedAStatus getStreamCommon(std::shared_ptr<IStreamCommon> *o) override { *o = s_; return ok(); }
	ScopedAStatus updateMetadata(const SourceMetadata &) override { return ok(); }
	ScopedAStatus updateOffloadMetadata(const AudioOffloadMetadata &) override { return no(); }
	ScopedAStatus getHwVolume(std::vector<float> *) override { return no(); }
	ScopedAStatus setHwVolume(const std::vector<float> &) override { return no(); }
	ScopedAStatus getAudioDescriptionMixLevel(float *) override { return no(); }
	ScopedAStatus setAudioDescriptionMixLevel(float) override { return no(); }
	ScopedAStatus getDualMonoMode(AudioDualMonoMode *) override { return no(); }
	ScopedAStatus setDualMonoMode(AudioDualMonoMode) override { return no(); }
	ScopedAStatus getRecommendedLatencyModes(std::vector<AudioLatencyMode> *) override { return no(); }
	ScopedAStatus setLatencyMode(AudioLatencyMode) override { return no(); }
	ScopedAStatus getPlaybackRateParameters(AudioPlaybackRate *) override { return no(); }
	ScopedAStatus setPlaybackRateParameters(const AudioPlaybackRate &) override { return no(); }
	ScopedAStatus selectPresentation(int32_t, int32_t) override { return no(); }
};

/* ---- the module ---- */
class Module : public BnModule {
	std::mutex lock_;
	std::vector<AudioPort> ports_;
	std::vector<AudioPortConfig> configs_;
	std::vector<AudioPatch> patches_;
	int32_t next_ = FIRST_CONFIG;
	std::shared_ptr<std::atomic<int>> open_ = std::make_shared<std::atomic<int>>(0);
	bool mic_mute_ = false;

	template <typename T> static auto by_id(T &v, int32_t id) { return std::find_if(v.begin(), v.end(), [id](const auto &e) { return e.id == id; }); }

	/* a complete configuration of a port */
	AudioPortConfig standard(const AudioPort &p) const
	{
		AudioPortConfig c;
		c.portId = p.id;
		c.sampleRate = Int{ RATE };
		c.channelMask = stereo();
		c.format = pcm16();
		c.flags = p.flags;
		c.ext = p.ext;
		return c;
	}

public:
	Module()
	{
		AudioProfile pr;
		pr.name = "48 kHz stereo";
		pr.format = pcm16();
		pr.channelMasks = { stereo() };
		pr.sampleRates = { RATE };

		AudioPort speaker;
		speaker.id = SPEAKER_PORT;
		speaker.name = "Speaker";
		speaker.profiles = { pr };
		speaker.flags = AudioIoFlags::make<AudioIoFlags::Tag::output>(0);
		AudioPortDeviceExt d;
		d.device.type.type = AudioDeviceType::OUT_SPEAKER;
		d.flags = 1 << AudioPortDeviceExt::FLAG_INDEX_DEFAULT_DEVICE;
		speaker.ext = AudioPortExt::make<AudioPortExt::Tag::device>(d);

		AudioPort mix;
		mix.id = MIX_PORT;
		mix.name = "primary output";
		mix.profiles = { pr };
		mix.flags = AudioIoFlags::make<AudioIoFlags::Tag::output>(1 << static_cast<int>(AudioOutputFlags::PRIMARY));
		AudioPortMixExt m;
		m.maxOpenStreamCount = m.maxActiveStreamCount = 1;
		mix.ext = AudioPortExt::make<AudioPortExt::Tag::mix>(m);

		ports_ = { speaker, mix };
		AudioPortConfig c = standard(speaker);
		c.id = next_++;
		configs_ = { c };
	}

	ScopedAStatus setModuleDebug(const ModuleDebug &) override { return no(); }
	ScopedAStatus getTelephony(std::shared_ptr<ITelephony> *o) override { o->reset(); return ok(); }
	ScopedAStatus getBluetooth(std::shared_ptr<IBluetooth> *o) override { o->reset(); return ok(); }
	ScopedAStatus getBluetoothA2dp(std::shared_ptr<IBluetoothA2dp> *o) override { o->reset(); return ok(); }
	ScopedAStatus getBluetoothLe(std::shared_ptr<IBluetoothLe> *o) override { o->reset(); return ok(); }
	ScopedAStatus connectExternalDevice(const AudioPort &, AudioPort *) override { return bad(); }  /* there are none to connect */
	ScopedAStatus disconnectExternalDevice(int32_t) override { return bad(); }
	ScopedAStatus prepareToDisconnectExternalDevice(int32_t) override { return bad(); }

	ScopedAStatus getAudioPatches(std::vector<AudioPatch> *o) override { std::lock_guard g(lock_); *o = patches_; return ok(); }
	ScopedAStatus getAudioPortConfigs(std::vector<AudioPortConfig> *o) override { std::lock_guard g(lock_); *o = configs_; return ok(); }
	ScopedAStatus getAudioPorts(std::vector<AudioPort> *o) override { *o = ports_; return ok(); }
	ScopedAStatus getAudioPort(int32_t id, AudioPort *o) override
	{
		const auto p = by_id(ports_, id);
		if (p == ports_.end())
			return bad();
		*o = *p;
		return ok();
	}
	ScopedAStatus getAudioRoutes(std::vector<AudioRoute> *o) override
	{
		AudioRoute r;
		r.sourcePortIds = { MIX_PORT };
		r.sinkPortId = SPEAKER_PORT;
		*o = { r };
		return ok();
	}
	ScopedAStatus getAudioRoutesForAudioPort(int32_t id, std::vector<AudioRoute> *o) override
	{
		return by_id(ports_, id) == ports_.end() ? bad() : getAudioRoutes(o);
	}

	ScopedAStatus openInputStream(const OpenInputStreamArguments &, OpenInputStreamReturn *) override { return bad(); }
	ScopedAStatus openOutputStream(const OpenOutputStreamArguments &a, OpenOutputStreamReturn *o) override
	{
		{
			std::lock_guard g(lock_);
			const auto c = by_id(configs_, a.portConfigId);
			if (c == configs_.end() || c->portId != MIX_PORT || a.bufferSizeFrames <= 0 || a.bufferSizeFrames > RATE)
				return bad();
		}
		if (open_->fetch_add(1)) {
			open_->fetch_sub(1);
			return state();
		}
		const int32_t frames = std::max(static_cast<int32_t>(a.bufferSizeFrames), MIN_FRAMES);
		auto s = ndk::SharedRefBase::make<Stream>(frames, [n = open_] { n->fetch_sub(1); });
		if (!s->start()) {
			ALOGE("no memory for the queues of a stream");
			(void)s->close();
			return ScopedAStatus::fromExceptionCode(EX_ILLEGAL_STATE);
		}
		s->describe(&o->desc, frames);
		o->stream = ndk::SharedRefBase::make<StreamOut>(s);
		ALOGI("output open: %d Hz, %d channels, %d frames", RATE, CHANNELS, frames);
		return ok();
	}
	ScopedAStatus getSupportedPlaybackRateFactors(SupportedPlaybackRateFactors *) override { return no(); }

	ScopedAStatus setAudioPortConfig(const AudioPortConfig &in, AudioPortConfig *out, bool *done) override
	{
		std::lock_guard g(lock_);
		auto old = configs_.end();
		int32_t port = in.portId;
		if (in.id) {
			old = by_id(configs_, in.id);
			if (old == configs_.end())
				return bad();
			port = old->portId;
		}
		const auto p = by_id(ports_, port);
		if (p == ports_.end())
			return bad();
		*out = in.id ? *old : standard(*p);
		*done = true;
		/* What is asked for and we cannot do is answered with what we can. */
		if (in.sampleRate && in.sampleRate->value != RATE)
			*done = false;
		if (in.channelMask && *in.channelMask != stereo())
			*done = false;
		if (in.format && *in.format != pcm16())
			*done = false;
		if (in.gain)
			*done = false;
		if (in.flags && *in.flags != p->flags)
			*done = false;
		if (!in.id && (!in.sampleRate || !in.channelMask || !in.format || !in.flags))
			*done = false;
		if (in.ext.getTag() == AudioPortExt::Tag::mix && p->id == MIX_PORT)
			out->ext = in.ext;      /* the handle and the use the client gives it */
		if (!*done)
			return ok();
		if (in.id) {
			*old = *out;
		} else {
			out->id = next_++;
			configs_.push_back(*out);
		}
		return ok();
	}
	ScopedAStatus resetAudioPortConfig(int32_t id) override
	{
		std::lock_guard g(lock_);
		const auto c = by_id(configs_, id);
		if (c == configs_.end())
			return bad();
		for (const auto &p : patches_)
			for (const auto &v : { p.sourcePortConfigIds, p.sinkPortConfigIds })
				if (std::find(v.begin(), v.end(), id) != v.end())
					return state();
		if (id == FIRST_CONFIG)
			*c = [&] { AudioPortConfig n = standard(ports_[0]); n.id = id; return n; }();
		else
			configs_.erase(c);
		return ok();
	}

	ScopedAStatus setAudioPatch(const AudioPatch &in, AudioPatch *out) override
	{
		std::lock_guard g(lock_);
		if (in.sourcePortConfigIds.size() != 1 || in.sinkPortConfigIds.size() != 1)
			return bad();
		const auto from = by_id(configs_, in.sourcePortConfigIds[0]), to = by_id(configs_, in.sinkPortConfigIds[0]);
		if (from == configs_.end() || to == configs_.end() || from->portId != MIX_PORT || to->portId != SPEAKER_PORT)
			return bad();
		*out = in;
		out->minimumStreamBufferSizeFrames = MIN_FRAMES;
		out->latenciesMs = { LATENCY_MS };
		if (in.id) {
			const auto p = by_id(patches_, in.id);
			if (p == patches_.end())
				return bad();
			*p = *out;
		} else {
			out->id = next_++;
			patches_.push_back(*out);
		}
		return ok();
	}
	ScopedAStatus resetAudioPatch(int32_t id) override
	{
		std::lock_guard g(lock_);
		const auto p = by_id(patches_, id);
		if (p == patches_.end())
			return bad();
		patches_.erase(p);
		return ok();
	}

	ScopedAStatus getMasterMute(bool *) override { return no(); }
	ScopedAStatus setMasterMute(bool) override { return no(); }
	ScopedAStatus getMasterVolume(float *) override { return no(); }
	ScopedAStatus setMasterVolume(float) override { return no(); }      /* audioserver does it itself */
	ScopedAStatus getMicMute(bool *o) override { std::lock_guard g(lock_); *o = mic_mute_; return ok(); }
	ScopedAStatus setMicMute(bool m) override { std::lock_guard g(lock_); mic_mute_ = m; return ok(); }
	ScopedAStatus getMicrophones(std::vector<MicrophoneInfo> *o) override { o->clear(); return ok(); }
	ScopedAStatus updateAudioMode(AudioMode) override { return ok(); }
	ScopedAStatus updateScreenRotation(ScreenRotation) override { return ok(); }
	ScopedAStatus updateScreenState(bool) override { return ok(); }
	ScopedAStatus getSoundDose(std::shared_ptr<ISoundDose> *o) override { o->reset(); return ok(); }
	ScopedAStatus generateHwAvSyncId(int32_t *) override { return no(); }
	ScopedAStatus getVendorParameters(const std::vector<std::string> &ids, std::vector<VendorParameter> *) override { return ids.empty() ? ok() : bad(); }
	ScopedAStatus setVendorParameters(const std::vector<VendorParameter> &p, bool) override { return p.empty() ? ok() : bad(); }
	ScopedAStatus addDeviceEffect(int32_t, const std::shared_ptr<IEffect> &) override { return no(); }
	ScopedAStatus removeDeviceEffect(int32_t, const std::shared_ptr<IEffect> &) override { return no(); }
	ScopedAStatus getMmapPolicyInfos(AudioMMapPolicyType, std::vector<AudioMMapPolicyInfo> *o) override { o->clear(); return ok(); }
	ScopedAStatus supportsVariableLatency(bool *o) override { *o = false; return ok(); }
	ScopedAStatus getAAudioMixerBurstCount(int32_t *) override { return no(); }
	ScopedAStatus getAAudioHardwareBurstMinUsec(int32_t *) override { return no(); }
	ScopedAStatus getFlushFromFrameSupport(const AudioPortConfig &, FlushFromFrameSupport *o) override { *o = FlushFromFrameSupport(); return ok(); }
};

/* No wishes of our own: audioserver then takes the rules it has built in. */
class Config : public BnConfig {
public:
	ScopedAStatus getSurroundSoundConfig(SurroundSoundConfig *o) override { *o = SurroundSoundConfig(); return ok(); }
	/* No strategies: the audio server then takes its own, which name their volume groups after the
	 * streams. The groups have to come from here, without them every volume has the range 0 to 0. */
	ScopedAStatus getEngineConfig(AudioHalEngineConfig *o) override
	{
		using aidl::android::media::audio::common::AudioHalVolumeCurve;
		using aidl::android::media::audio::common::AudioHalVolumeGroup;
		using Category = AudioHalVolumeCurve::DeviceCategory;
		using Points = std::vector<AudioHalVolumeCurve::CurvePoint>;
		auto point = [](int index, int mb) { AudioHalVolumeCurve::CurvePoint p; p.index = static_cast<int8_t>(index); p.attenuationMb = mb; return p; };
		/* attenuation in hundredths of a decibel, the usual curves of AOSP */
		const Points media = { point(1, -5800), point(20, -4000), point(60, -1700), point(100, 0) };
		const Points headset = { point(1, -4950), point(33, -3350), point(66, -1700), point(100, 0) };
		const Points sounds = { point(1, -4680), point(42, -2070), point(85, -540), point(100, 0) };   /* clicks, rings, alarms */
		const Points full = { point(0, 0), point(100, 0) };
		const struct { const char *stream; const Points *speaker, *other; } streams[] = {
			{ "AUDIO_STREAM_VOICE_CALL", &media, &headset },    { "AUDIO_STREAM_SYSTEM", &sounds, &headset },
			{ "AUDIO_STREAM_RING", &sounds, &headset },         { "AUDIO_STREAM_MUSIC", &media, &media },
			{ "AUDIO_STREAM_ALARM", &sounds, &headset },        { "AUDIO_STREAM_NOTIFICATION", &sounds, &headset },
			{ "AUDIO_STREAM_BLUETOOTH_SCO", &media, &headset }, { "AUDIO_STREAM_ENFORCED_AUDIBLE", &sounds, &headset },
			{ "AUDIO_STREAM_DTMF", &sounds, &headset },         { "AUDIO_STREAM_TTS", &full, &full },
			{ "AUDIO_STREAM_ACCESSIBILITY", &media, &media },   { "AUDIO_STREAM_ASSISTANT", &media, &media },
		};
		*o = AudioHalEngineConfig();
		for (const auto &s : streams) {
			AudioHalVolumeGroup g;
			g.name = s.stream;
			g.minIndex = g.maxIndex = AudioHalVolumeGroup::INDEX_DEFERRED_TO_AUDIO_SERVICE;   /* it knows how many steps */
			for (Category c : { Category::HEADSET, Category::SPEAKER, Category::EARPIECE, Category::EXT_MEDIA, Category::HEARING_AID }) {
				AudioHalVolumeCurve v;
				v.deviceCategory = c;
				v.curvePoints = c == Category::SPEAKER ? *s.speaker : *s.other;
				g.volumeCurves.push_back(std::move(v));
			}
			o->volumeGroups.push_back(std::move(g));
		}
		return ok();
	}
};

/* audioserver does not start without a list of effects. Ours is empty. */
class Effects : public aidl::android::hardware::audio::effect::BnFactory {
public:
	ScopedAStatus queryEffects(const std::optional<AudioUuid> &, const std::optional<AudioUuid> &, const std::optional<AudioUuid> &,
				   std::vector<aidl::android::hardware::audio::effect::Descriptor> *o) override { o->clear(); return ok(); }
	ScopedAStatus queryProcessing(const std::optional<aidl::android::hardware::audio::effect::Processing::Type> &,
				      std::vector<aidl::android::hardware::audio::effect::Processing> *o) override { o->clear(); return ok(); }
	ScopedAStatus createEffect(const AudioUuid &, std::shared_ptr<IEffect> *) override { return bad(); }
	ScopedAStatus destroyEffect(const std::shared_ptr<IEffect> &) override { return bad(); }
};

} // namespace

std::shared_ptr<ndk::ICInterface> nx2_audio_module() { return ndk::SharedRefBase::make<Module>(); }
std::shared_ptr<ndk::ICInterface> nx2_audio_config() { return ndk::SharedRefBase::make<Config>(); }
std::shared_ptr<ndk::ICInterface> nx2_audio_effects() { return ndk::SharedRefBase::make<Effects>(); }
