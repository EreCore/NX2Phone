/* SPDX-License-Identifier: GPL-2.0-or-later
 * Read Linux address intervals including their permissions and optional names.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#ifndef NX2_SWITCH2
#include "mem_proc.h"
#include "mem_common.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int mem_proc_maps(uint64_t limit, mem_region_fn visit, void *arg)
{
	FILE *f = fopen("/proc/self/maps", "r");
	if (!f)
		return errno;
	char *line = NULL;
	size_t capacity = 0;
	int rc = 0;
	for (;;) {
		if (mem_exit_wanted()) {
			rc = ECANCELED;
			break;
		}
		if (getline(&line, &capacity, f) < 0) {
			if (!feof(f))
				rc = errno ? errno : EIO;
			break;
		}
		unsigned long long lo, hi;
		char perms[5];
		int pos = 0;
		if (sscanf(line, "%llx-%llx %4s %*s %*s %*s %n", &lo, &hi, perms, &pos) != 3 || !pos || hi <= lo) {
			rc = EINVAL;
			break;
		}
		if (lo >= limit)
			break;
		char *name = line + pos;
		name[strcspn(name, "\n")] = 0;
		rc = visit(lo, hi < limit ? hi : limit, perms, name, arg);
		if (rc)
			break;
	}
	free(line);
	if (fclose(f))
		return errno;
	return rc;
}
#endif
