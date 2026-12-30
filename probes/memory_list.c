/* SPDX-License-Identifier: GPL-2.0-or-later
 * Run the low-address probe before measuring the image table.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include "probe.h"
#include "map_image.h"

const struct nx2p_probe nx2p_probes_memory[] = {
	{ "M2", MEM_LOW_PHASE, "Free address space below 4 GiB", NX2P_RUNTIME, mem_low_run },
	{ "M3", MAP_PHASE, "Number and duration of memory images", NX2P_RUNTIME, map_many_run },
	{ 0 },
};
