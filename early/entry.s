// SPDX-License-Identifier: GPL-2.0-or-later
// NX2Phone - the first instructions.
// Project maintainer: EreCore (Dean Schroeder)
//
// libounce's own start code runs unchanged. Its first call, __nx_dynamic
// (clears .bss, applies the relocations), is linked with --wrap: this stub is
// reached about ten instructions after the entry, before anything can have
// gone wrong. It may only use registers and .data, addressed relative to the
// program counter, and only system registers that NX2PC has read on this
// console before: a refused read would end the game before the first line.
// The start code has kept the entry state:
//   x25 = x0 (loader's list), x26 = x1 (main thread), x27 = x30, x28 = sp
//   x0, x1 = arguments of __nx_dynamic, must stay as they are

	.section .data.nx2p_entry, "aw", %progbits
	.balign 16
	.global nx2p_first_tick
nx2p_first_tick:
	.xword 0
	.xword 0
	.global nx2p_entry
nx2p_entry:                     // struct nx2p_entry_state, early.h
	.fill 16, 8, 0
	.global nx2p_exceptions
nx2p_exceptions:                // how often the exception entry was reached, and the last x0/x1
	.xword 0
	.xword 0
	.xword 0

	.section .text.nx2p_entry, "ax", %progbits
	.balign 4
	.global __wrap___nx_dynamic
	.type __wrap___nx_dynamic, %function
__wrap___nx_dynamic:
	mrs	x9, cntpct_el0
	adrp	x10, nx2p_first_tick
	str	x9, [x10, #:lo12:nx2p_first_tick]
	adrp	x10, nx2p_entry
	add	x10, x10, #:lo12:nx2p_entry
	stp	x25, x26, [x10]
	stp	x27, x28, [x10, #16]
	stp	x29, x18, [x10, #32]
	stp	x0, x30, [x10, #48]
	mrs	x11, tpidrro_el0
	mrs	x12, tpidr_el0
	stp	x11, x12, [x10, #64]
	mrs	x11, cntfrq_el0
	mov	x12, #1
	stp	x11, x12, [x10, #80]
	b	__real___nx_dynamic
	.size __wrap___nx_dynamic, . - __wrap___nx_dynamic

// Horizon enters here for a CPU exception, with the interrupted thread's
// registers except x0-x8, which it saved (x1 points to them). x0 = kind.
// libounce's handler code pushes to the stack first. After a stack overflow
// that would be the next exception, so it gets a stack of its own.
	.global __wrap___libnx_exception_entry
	.type __wrap___libnx_exception_entry, %function
__wrap___libnx_exception_entry:
	adrp	x2, nx2p_exceptions
	add	x2, x2, #:lo12:nx2p_exceptions
	ldr	x3, [x2]
	add	x3, x3, #1
	str	x3, [x2]
	stp	x0, x1, [x2, #8]
	adrp	x2, nx2p_exception_push_top
	add	x2, x2, #:lo12:nx2p_exception_push_top
	mov	sp, x2
	b	__real___libnx_exception_entry
	.size __wrap___libnx_exception_entry, . - __wrap___libnx_exception_entry

	.section .bss.nx2p_exception_push, "aw", %nobits
	.balign 16
	.space 4096
nx2p_exception_push_top:
	.space 16
