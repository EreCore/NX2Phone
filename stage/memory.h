/* SPDX-License-Identifier: GPL-2.0-or-later
 * Ends programs before memory runs out, as Android's lmkd does on a phone.
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * lmkd runs here as well, but it asks the kernel how much is left, and the
 * kernel does not know: the programs' memory comes from the host. Which
 * program goes first is Android's own decision. system_server gives each a
 * value, and lmkd writes it to /proc/<pid>/oom_score_adj: below 0 the system,
 * 0 what the user sees, 200 what he would notice, 600 the home screen, 700 the
 * app before this one, from 900 on what is only kept in case it is wanted
 * again. The console also runs out of other things: places in its loader and
 * room below 4 GiB, which every Java program needs for its heap.
 *
 * It looks five times a second. A game can ask for more in between than is left,
 * so whoever gets nothing waits here until there is room (rt/mm/room.h).
 */
#ifndef NX2P_MEMORY_H
#define NX2P_MEMORY_H
#include <stdint.h>

void memory_poll(uint64_t now);   /* on the main thread, as often as it likes */
unsigned memory_ended(void);      /* how many programs it has ended */
void memory_close(void);          /* nobody watches any more: who gets no memory is told so at once */
#endif
