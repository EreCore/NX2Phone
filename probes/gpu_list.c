/* SPDX-License-Identifier: GPL-2.0-or-later
 * The list of the "gpu" probes.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include "probe.h"
#include "gpu_m8.h"

#ifndef NX2P_STAGE
#define NX2P_STAGE "S0"
#endif

const struct nx2p_probe nx2p_probes_gpu[] = {
	{
		.id = "M8",
		.phase = NX2P_STAGE ".GPU",
		.title = "Graphics: EGL, shared images, output, contexts",
		.channel = NX2P_GPU,
		.run = nx2p_gpu_m8_run,
	},
	{ 0 },
};

const struct nx2p_probe nx2p_probes_gpu_share[] = {
	{
		.id = "M11",
		.phase = NX2P_STAGE ".GPU",
		.title = "Graphics: contexts that share their textures",
		.channel = NX2P_GPU,
		.run = nx2p_gpu_m11_run,
	},
	{ 0 },
};
