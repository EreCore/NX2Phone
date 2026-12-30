/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef NX2_ELF_PLAN_H
#define NX2_ELF_PLAN_H
#include "../rt.h"
#include "rewrite.h"
#include "selfhash.h"

struct nx2_file_key {
	uint64_t dev, ino, size, mtime, mtime_ns, ctime, ctime_ns, cntfrq;
	uint64_t base;         /* where the object begins in the file (an APK holds several) */
};

/* All offsets are relative. No relocated, writable or mapped pages are
 * retained. In-place sites participate in validation but need no island. */
struct nx2_plan {
	struct nx2_rewrite_stats stats;
	uint64_t fingerprint;
	int count;
	int quiet;             /* nx2_quiet_crashes found some: look again at every load */
	struct nx2_selfhash hash;
	struct nx2_site *sites;
};

int nx2_file_key(int fd, struct nx2_file_key *key);
uint64_t nx2_fingerprint(uint64_t seed, const void *buf, uint64_t len);
int nx2_plan_lookup(const struct nx2_file_key *key, uint64_t hash, struct nx2_plan *plan);
void nx2_plan_store(const struct nx2_file_key *key, uint64_t hash, const struct nx2_plan *plan);
#endif
