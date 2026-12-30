/* SPDX-License-Identifier: GPL-2.0-or-later
 * Project maintainer: EreCore (Dean Schroeder) */
#ifndef NX2P_RUNNER_H
#define NX2P_RUNNER_H
#include "probe.h"

struct nx2p_tally { int run, ok, failed, skipped, leaks; };
/* Runs a list, each probe between two looks at memory, threads and images. */
void nx2p_run_list(const struct nx2p_probe *list, struct nx2p_tally *t);
/* Writes environment.json with all values given so far. */
int nx2p_write_results(void);
/* maps.txt: the process' memory map, with a heading */
void nx2p_write_map(const char *why);
#endif
