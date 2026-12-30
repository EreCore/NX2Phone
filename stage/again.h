/* SPDX-License-Identifier: GPL-2.0-or-later
 * Programs that are back at once whenever they are ended, because the system or an app holds them.
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * Ending one of them frees nothing: it is there again within a second, and starting takes more for a while than it had.
 * One service went twenty times in a minute, and what was free fell from 431 to 111 MiB meanwhile (run 0076). Android knows
 * who holds whom and we do not, but it shows: the second time in a row that one comes back so soon, it stays.
 */
#ifndef NX2P_STAGE_AGAIN_H
#define NX2P_STAGE_AGAIN_H

#include <stdint.h>

struct again {
	struct {
		char name[64];
		uint64_t ended;         /* when that was done last, 0: nobody */
		int back;               /* how many times in a row the next one was there at once */
	} one[16];
};

/* This program, which has run since then, was ended now. */
void again_ended(struct again *a, const char *name, uint64_t since, uint64_t now);
/* Would this one, which has run since then, only be back? */
int again_held(const struct again *a, const char *name, uint64_t since);

#endif
