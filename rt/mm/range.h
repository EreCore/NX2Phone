/* SPDX-License-Identifier: GPL-2.0-or-later
 * Is a guest's address one that the guest may use? (WP15)
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * There is no MMU between guests, kernel and host: a wrong pointer in a
 * system call would end the whole program. Every copy between kernel and
 * guest goes through here (kernel patch 0020) and so does what the runtime
 * reads and writes itself; a bad pointer is EFAULT, as on any Linux.
 *
 * owner is the process whose memory it is: nx2_mm_owner(t->proc).
 */
#ifndef NX2P_RANGE_H
#define NX2P_RANGE_H
#include <stddef.h>
#include <stdint.h>

struct nx2_proc;

/* How many bytes from addr on the guest may read (write = 0) or write, at most
 * len. Takes no lock. */
uint64_t nx2_range_ok(struct nx2_proc *owner, uint64_t addr, uint64_t len, int write);
/* Copies between a buffer of ours and the guest. 0 or -EFAULT; what lies
 * before the bad page is copied. */
int nx2_range_copy(struct nx2_proc *owner, void *local, uint64_t addr, size_t n, int to_guest);
/* A string of the guest, always terminated: 0, -EFAULT, or -ENAMETOOLONG when
 * it is longer than out (then its beginning is there). */
int nx2_range_string(struct nx2_proc *owner, char *out, uint64_t addr, size_t capacity);
/* a string, and a NULL-terminated list of strings, that the guest may read */
int nx2_range_string_ok(struct nx2_proc *owner, uint64_t addr);
int nx2_range_vector_ok(struct nx2_proc *owner, uint64_t addr);
/* A system call with pointers of the guest. lkl_syscall() without this is for
 * our own buffers. The second also lets the kernel read [input, input + len),
 * which is ours. */
long nx2_range_syscall(struct nx2_proc *owner, long nr, long *args);
long nx2_range_syscall_input(struct nx2_proc *owner, long nr, long *args, const void *input, size_t len);
#endif
