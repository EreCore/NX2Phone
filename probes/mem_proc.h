/* SPDX-License-Identifier: GPL-2.0-or-later
 * Walk the native process map shared by M10 and the Linux low-address probe.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#ifndef NX2P_MEM_PROC_H
#define NX2P_MEM_PROC_H

#include <stdint.h>

typedef int (*mem_region_fn)(uint64_t begin, uint64_t end, const char *perms, const char *name, void *arg);
int mem_proc_maps(uint64_t limit, mem_region_fn visit, void *arg);

#endif
