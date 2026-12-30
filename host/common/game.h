/* SPDX-License-Identifier: GPL-2.0-or-later
 * What the game we run in gives decides how much can be done in it, not its name.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#ifndef NX2_GAME_H
#define NX2_GAME_H
#include <stdint.h>

/* Mario Kart World has 9024 MiB, 65536 KiB for the kernel's own tables and six cores. The same game under another
 * number had exactly the same, and the phone refused it for that number (run 0095). */
#define NX2_GAME_MEMORY (8800ULL << 20)
#define NX2_GAME_SYSRES (64ULL << 20)
#define NX2_GAME_CORES 6

/* "mkw": as much as Mario Kart World gives; "civ7": Civilization VII; "generic": less than that */
static inline const char *nx2_game_profile(uint64_t title, uint64_t memory, uint64_t sysres, int cores)
{
	if (title == 0x0100c3601518c000ULL)
		return "civ7";
	return title == 0x0400c3f00006e000ULL ||
	       (memory >= NX2_GAME_MEMORY && sysres >= NX2_GAME_SYSRES && cores >= NX2_GAME_CORES) ? "mkw" : "generic";
}
#endif
