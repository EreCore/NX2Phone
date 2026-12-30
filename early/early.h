/* SPDX-License-Identifier: GPL-2.0-or-later
 * NX2Phone - what runs before main() and after it.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#ifndef NX2P_EARLY_H
#define NX2P_EARLY_H
#include <stdint.h>

/* entry.s fills it; .data, so it survives the clearing of .bss */
struct nx2p_entry_state {
	uint64_t x0, x1, x30, sp;            /* as the loader entered the program */
	uint64_t x29, x18;
	uint64_t base, back;                 /* start of this module; where __nx_dynamic returns to */
	uint64_t tpidrro, tpidr;
	uint64_t cntfrq, valid;
	uint64_t spare[4];
};
extern struct nx2p_entry_state nx2p_entry;
extern uint64_t nx2p_exceptions[3];

/* early/exit.c: how main() wants the program to end */
enum { NX2P_LEAVE_MENU = 0, NX2P_LEAVE_GAME };
void nx2p_leave(int how, const char *why);
void nx2p_leave_to(const char *program);     /* instead of the menu; NULL: the menu */
/* nonzero if the card was mounted and the log files are open */
extern int nx2p_card_ok;
#endif
