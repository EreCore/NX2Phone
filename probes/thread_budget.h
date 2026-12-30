/* SPDX-License-Identifier: GPL-2.0-or-later
 * The live thread budget shared by the environment and thread probes.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#ifndef NX2P_THREAD_BUDGET_H
#define NX2P_THREAD_BUDGET_H

#include "nx2host.h"
#ifdef NX2_SWITCH2
#include <switch.h>
#endif

static inline int thread_free_count(uint64_t *left)
{
#ifdef NX2_SWITCH2
	u64 available;
	Result rc = svcGetInfo(&available, InfoType_FreeThreadCount, CUR_PROCESS_HANDLE, 0);
	if (R_SUCCEEDED(rc))
		*left = available;
	return (int)rc;
#else
	struct nx2h_stats st;
	nx2h_stats(&st);
	int limit = nx2h_info()->thread_limit;
	if (!limit || st.threads > limit)
		return NX2H_EINVAL;
	*left = (uint64_t)(limit - st.threads);
	return 0;
#endif
}

#endif
