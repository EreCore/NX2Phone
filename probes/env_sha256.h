/* SPDX-License-Identifier: GPL-2.0-or-later
 * Streaming SHA-256 for the files next to the executable.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#ifndef NX2P_ENV_SHA256_H
#define NX2P_ENV_SHA256_H

#include <stddef.h>
#include <stdint.h>

struct env_sha256 {
	uint32_t h[8];
	uint64_t bytes;
	uint8_t block[64];
};

void env_sha256_init(struct env_sha256 *s);
void env_sha256_update(struct env_sha256 *s, const void *data, size_t len);
void env_sha256_final(struct env_sha256 *s, char hex[65]);

#endif
