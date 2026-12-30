/* SPDX-License-Identifier: GPL-2.0-or-later
 * Which pages may a system call of a guest touch, and whose are they?
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * Guests, kernel and host share one address space and no exception reaches
 * us, so one wrong pointer in a system call would end everything. The memory
 * management enters here what it gives to a program (rt/mm/mm.c), the host
 * takes out what it is about to take away (nx2h_data_*, nx2h_image_unmap),
 * and every copy between kernel and guest asks page by page.
 *
 * Asking and copying take no lock and never wait: they also happen while the
 * library kernel's only CPU is held. Whoever takes rights away waits for the
 * copies that are under way, a page each at most. Nobody waits the other way
 * round, so there is no order of locks to keep. docs/architecture.md says why.
 */
#ifndef NX2H_PAGES_H
#define NX2H_PAGES_H
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { NX2H_PAGES_R = 1, NX2H_PAGES_W = 2 };         /* as NX2H_PROT_R and _W */
enum { NX2H_PAGES_GET, NX2H_PAGES_PUT, NX2H_PAGES_ZERO };
#define NX2H_PAGES_ALL 0u                            /* owner: every program */

/* [addr, addr + len) belongs to owner now, with these rights. 0 or NX2H_ENOMEM
 * (then nothing was entered). */
int nx2h_pages_set(uint64_t addr, uint64_t len, unsigned rights, uint32_t owner);
/* Of [addr, addr + len), what belongs to owner is nobody's any more. */
void nx2h_pages_clear(uint64_t addr, uint64_t len, uint32_t owner);
/* The host is about to leave these pages no more than rights: whoever owns
 * them. Back when no copy uses them otherwise. */
void nx2h_pages_limit(uint64_t addr, uint64_t len, unsigned rights);

/* Copies n bytes between local and the memory of program who. How many bytes
 * were not copied: 0 is success, more than 0 a pointer the program may not
 * use, everything before it is copied (as copy_from_user does it). */
size_t nx2h_pages_copy(uint32_t who, void *local, uint64_t addr, size_t n, int op);
/* How many bytes from addr on program who may read or write, n at most. */
size_t nx2h_pages_ok(uint32_t who, uint64_t addr, size_t n, int write);

#ifdef __cplusplus
}
#endif
#endif
