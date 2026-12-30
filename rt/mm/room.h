/* SPDX-License-Identifier: GPL-2.0-or-later
 * When a program asks for memory and there is none.
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * On a phone that does not happen: the kernel ends programs in the background
 * while the one in front waits for its page. Here mmap() said ENOMEM, and what
 * comes then ends more than the program. A game's engine goes on with the
 * address 0, the console does not let us catch that, and closes the game we
 * live in (a game, run 0045). So the call waits for whoever watches over the
 * memory (stage/memory.c) and is made again. If nobody else can go, the program
 * itself does, in order, instead of taking everything along.
 *
 * Addresses can run out as well. All programs share the 192 GiB where code can
 * lie, and one with a web page in it keeps about 50 of them.
 */
#ifndef NX2_ROOM_H
#define NX2_ROOM_H
#include <stdint.h>

#define NX2_ROOM_ADDRESSES (1ULL << 63)      /* in bytes: a reservation, it takes no memory */
enum { NX2_ROOM_AGAIN = 1, NX2_ROOM_NONE = 0, NX2_ROOM_END = -1 };
/* Called on the thread of the program that got nothing, without any lock, and
 * may take its time. AGAIN: there may be room now; NONE: tell it ENOMEM; END:
 * the program has to go. NULL: ENOMEM as always. */
extern int (*nx2_make_room)(int pid, uint64_t bytes);
#endif
