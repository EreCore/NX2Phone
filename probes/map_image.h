/* SPDX-License-Identifier: GPL-2.0-or-later
 * Ownership and timing for the stage zero image probes.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#ifndef NX2P_MAP_IMAGE_H
#define NX2P_MAP_IMAGE_H

#include "nx2host.h"

#define MEM_LOW_PHASE NX2P_STAGE ".MEM.LOW4G"
#define MAP_PHASE NX2P_STAGE ".MEM.IMAGES"

struct map_image {
	void *stage;
	uint64_t address, size;
};

int map_install(const char *phase, struct map_image *im, uint64_t dst, uint64_t size,
		const struct nx2h_range *ranges, int nranges, int code, uint64_t *ns);
int map_remove(const char *phase, struct map_image *im, uint64_t *ns);
int mem_low_run(void);
int map_many_run(void);

#endif
