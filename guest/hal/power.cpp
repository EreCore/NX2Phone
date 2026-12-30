/* SPDX-License-Identifier: GPL-2.0-or-later
 * NX2Phone's power HAL (android.hardware.power V7): HintManagerService asks it
 * what the device can do and does not start without an answer. Horizon sets
 * the clocks for the game it believes to run, we cannot change them: nothing
 * is supported, and that is what every question here is answered with.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include <vector>

#include <aidl/android/hardware/power/BnPower.h>

#include "hal.h"

using namespace aidl::android::hardware::power;
using ndk::ScopedAStatus;

namespace {

class Nx2Power : public BnPower {
	static ScopedAStatus no() { return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION); }

public:
	ScopedAStatus setMode(Mode, bool) override { return ScopedAStatus::ok(); }          /* oneway: no one hears an error */
	ScopedAStatus isModeSupported(Mode, bool *o) override { *o = false; return ScopedAStatus::ok(); }
	ScopedAStatus setBoost(Boost, int32_t) override { return ScopedAStatus::ok(); }
	ScopedAStatus isBoostSupported(Boost, bool *o) override { *o = false; return ScopedAStatus::ok(); }
	ScopedAStatus createHintSession(int32_t, int32_t, const std::vector<int32_t> &, int64_t, std::shared_ptr<IPowerHintSession> *) override { return no(); }
	ScopedAStatus getHintSessionPreferredRate(int64_t *) override { return no(); }
	ScopedAStatus createHintSessionWithConfig(int32_t, int32_t, const std::vector<int32_t> &, int64_t, SessionTag, SessionConfig *,
						  std::shared_ptr<IPowerHintSession> *) override { return no(); }
	ScopedAStatus getSessionChannel(int32_t, int32_t, ChannelConfig *) override { return no(); }
	ScopedAStatus closeSessionChannel(int32_t, int32_t) override { return ScopedAStatus::ok(); }
	ScopedAStatus getSupportInfo(SupportInfo *o) override { *o = SupportInfo(); return ScopedAStatus::ok(); }   /* all false, all zero */
	ScopedAStatus getCpuHeadroom(const CpuHeadroomParams &, CpuHeadroomResult *) override { return no(); }
	ScopedAStatus getGpuHeadroom(const GpuHeadroomParams &, GpuHeadroomResult *) override { return no(); }
	ScopedAStatus sendCompositionData(const std::vector<CompositionData> &) override { return ScopedAStatus::ok(); }
	ScopedAStatus sendCompositionUpdate(const CompositionUpdate &) override { return ScopedAStatus::ok(); }
};

} // namespace

std::shared_ptr<ndk::ICInterface> nx2_power() { return ndk::SharedRefBase::make<Nx2Power>(); }
