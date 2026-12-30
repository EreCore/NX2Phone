/* SPDX-License-Identifier: GPL-2.0-or-later
 * A library that hashes its own code when it is loaded: BoringSSL with its
 * FIPS module (libcrypto.so, which most programs of the phone system load).
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * Its build writes an HMAC over the module's code and constants into the
 * library, and a constructor compares. The loader has to change words of that
 * code (rewrite.h: here the clock of the jitter entropy, which Horizon only
 * lets programs read by its other name), and the library then ends the program.
 * So the loader does what the build did, for the code as it runs here. The
 * check stays: it still finds every other change.
 *
 * Nothing is taken for granted: the borders are read from the function that
 * checks, and are believed only if the HMAC over the unchanged bytes is the one
 * in the library. If it is not, the library stays as it is and says so itself.
 */
#ifndef NX2P_SELFHASH_H
#define NX2P_SELFHASH_H
#include <stdint.h>
#include "image.h"

struct nx2_selfhash {
	uint64_t text, text_end, ro, ro_end;   /* counted from the first page of the object */
	uint64_t at;                           /* the HMAC, 32 bytes; 0: the object has none */
	int constant;                          /* renewed holds what belongs there after the changes */
	uint8_t renewed[32];
};

/* image: the object in memory layout, unchanged. 1: h is known. */
int nx2_selfhash_find(const uint8_t *image, const struct nx2_elf *e, const char *path, struct nx2_selfhash *h);
/* image: the same after the changes. constant: they will be the same words next time. */
void nx2_selfhash_renew(uint8_t *image, struct nx2_selfhash *h, int constant);
#endif
