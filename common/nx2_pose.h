/* SPDX-License-Identifier: GPL-2.0-or-later
 * One tmpfs sample from the handheld sensor, in milligravity units.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#pragma once
#include <stdint.h>
#define NX2_POSE "/nx2/pose"
union nx2_pose {
	struct { int16_t x, y, z, side; } v;
	uint64_t bits;
};
