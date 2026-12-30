/* SPDX-License-Identifier: GPL-2.0-or-later
 * Interface to the scheduler register test.
 * Project maintainer: EreCore (Dean Schroeder)
 */
#ifndef NX2P_THREAD_REGS_H
#define NX2P_THREAD_REGS_H

#include <stdint.h>

/* Returns a bit per failed group (x18, TPIDR, SIMD/FPCR), or a Linux syscall error. */
int thread_regs_asm(uint64_t pattern, uint64_t fpcr, const volatile uint32_t *stop, volatile uint32_t *ready);

#endif
