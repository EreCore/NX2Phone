/* SPDX-License-Identifier: GPL-2.0-or-later
 * The small hardware services of NX2Phone share one process: here every
 * process costs tens of MiB, there are no pages to share.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#pragma once
#include <memory>
#include <android/binder_interface_utils.h>

std::shared_ptr<ndk::ICInterface> nx2_health();
std::shared_ptr<ndk::ICInterface> nx2_sensors();
std::shared_ptr<ndk::ICInterface> nx2_power();
std::shared_ptr<ndk::ICInterface> nx2_audio_module();
std::shared_ptr<ndk::ICInterface> nx2_audio_config();
std::shared_ptr<ndk::ICInterface> nx2_audio_effects();
