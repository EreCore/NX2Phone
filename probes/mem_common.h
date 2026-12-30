/* SPDX-License-Identifier: GPL-2.0-or-later
 * Shared progress and error handling for the stage zero measurements.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#ifndef NX2P_MEM_COMMON_H
#define NX2P_MEM_COMMON_H

#include "app.h"
#include "probe.h"
#include "nx2host.h"

#define MEM_MIB (UINT64_C(1) << 20)
#define MEM_LEN(a) (sizeof(a) / sizeof((a)[0]))
#define MEM_U64(v) ((unsigned long long)(v))

static inline int mem_exit_wanted(void)
{
	nx2p_beat();
	return nx2p_app_exit_wanted();
}

static inline void mem_skip(int channel, const char *phase, const char *reason)
{
	nx2p_log(channel, NX2P_K, phase, "SKIP", "%s", reason);
}

static inline void mem_host_error(const char *phase, const char *call, int rc)
{
	nx2p_log(NX2P_RUNTIME, NX2P_K, phase, "FAIL", "%s rc=%d (%s)", call, rc, nx2h_strerror(rc));
}

#endif
