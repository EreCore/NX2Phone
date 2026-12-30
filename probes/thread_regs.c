/* SPDX-License-Identifier: GPL-2.0-or-later
 * Hold live AArch64 register patterns across scheduling without any C calls or compiler spills.
 *
 * Two questions, asked apart (the first run on the console mixed them):
 *   - a thread that is interrupted while it computes: everything must be back
 *   - a thread that makes a system call: Horizon follows the calling
 *     convention and keeps only d8 to d15, unlike Linux
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include "thread_regs.h"

#ifdef __aarch64__
#ifdef NX2_SWITCH2
/* svcSleepThread is void. -2 yields to any thread, 100000 sleeps for 100 us. */
#define YIELD "mov x0, #-2\n svc #0x0b\n"
#define SLEEP "mov x0, #50000\n lsl x0, x0, #1\n svc #0x0b\n"
#else
#include <asm/unistd.h>
#define STR_(n) #n
#define STR(n) STR_(n)
#define YIELD "mov x8, #" STR(__NR_sched_yield) "\n svc #0\n cbnz x0, 4f\n"
#define SLEEP "mov x8, #" STR(__NR_nanosleep) "\n mov x0, sp\n mov x1, #0\n svc #0\n cbnz x0, 4f\n"
#endif

#define EACH_VECTOR ".irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31\n"

/* x19-x24 survive both syscall ABIs. Save all ABI-preserved lanes, the platform
 * register, FPCR and the real thread pointer before installing any patterns.
 * All exits including syscall errors pass through the same restoration path. */
#define FILL \
	"msr fpcr, x20\n" \
	EACH_VECTOR \
	"add x4, x19, #\\n\n" \
	"mvn x5, x4\n" \
	"fmov d\\n, x4\n" \
	"mov v\\n\\().d[1], x5\n" \
	".endr\n"
/* w7 becomes 1 if one of the lower, w6 if one of the upper halves is not as filled */
#define COMPARE(list) \
	".irp n," list "\n" \
	"add x4, x19, #\\n\n" \
	"fmov x5, d\\n\n" \
	"cmp x4, x5\n" \
	"csinc w7, w7, wzr, eq\n" \
	"mov x5, v\\n\\().d[1]\n" \
	"mvn x5, x5\n" \
	"cmp x4, x5\n" \
	"csinc w6, w6, wzr, eq\n" \
	".endr\n"
#define KEPT "8,9,10,11,12,13,14,15"
#define SCRATCH "0,1,2,3,4,5,6,7,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31"

__asm__(
	".text\n"
	".p2align 2\n"
	".global thread_regs_asm\n"
	".type thread_regs_asm, %function\n"
	"thread_regs_asm:\n"
	"sub sp, sp, #224\n"
	"stp x18, x19, [sp, #16]\n"
	"stp x20, x21, [sp, #32]\n"
	"stp x22, x23, [sp, #48]\n"
	"mrs x4, tpidr_el0\n"
	"mrs x5, fpcr\n"
	"stp x4, x5, [sp, #64]\n"
	"stp q8, q9, [sp, #80]\n"
	"stp q10, q11, [sp, #112]\n"
	"stp q12, q13, [sp, #144]\n"
	"stp q14, q15, [sp, #176]\n"
	"str x24, [sp, #208]\n"
	"mov x19, x0\n"
	"mov x20, x1\n"
	"mov x21, x2\n"
	"mov x22, #0\n"
	"ror x23, x19, #17\n"
	"mov x4, #50000\n lsl x4, x4, #1\n"
	"stp xzr, x4, [sp]\n"
	"mov x18, x19\n"
	"msr tpidr_el0, x23\n"
	FILL
	"mov w4, #1\n"
	"stlr w4, [x3]\n"
	"1:\n"
	/* compute for a while: only an interruption can change anything here */
	"mov x4, x19\n"
	"mov w5, #60000\n"
	"2:\n"
	"madd x4, x4, x19, x23\n"
	"subs w5, w5, #1\n"
	"b.ne 2b\n"
	"mrs x4, fpcr\n"
	"cmp x4, x20\n"
	"cset w7, ne\n"
	"mov w6, #0\n"
	COMPARE(KEPT)
	COMPARE(SCRATCH)
	"orr w7, w7, w6\n"
	"orr w22, w22, w7, lsl #5\n"
	YIELD
	SLEEP
	"cmp x18, x19\n"
	"cset w4, ne\n"
	"orr w22, w22, w4\n"
	"mrs x4, tpidr_el0\n"
	"cmp x4, x23\n"
	"cset w4, ne\n"
	"orr w22, w22, w4, lsl #1\n"
	"mrs x4, fpcr\n"
	"cmp x4, x20\n"
	"cset w4, ne\n"
	"orr w22, w22, w4, lsl #3\n"
	"mov w6, #0\n"
	"mov w7, #0\n"
	COMPARE(KEPT)
	"orr w22, w22, w7, lsl #2\n"
	COMPARE(SCRATCH)
	"orr w7, w7, w6\n"
	"orr w22, w22, w7, lsl #4\n"
	FILL
	"ldar w4, [x21]\n"
	"cbz w4, 1b\n"
	"mov w0, w22\n"
	"4:\n"
	"ldp x4, x5, [sp, #64]\n"
	"msr tpidr_el0, x4\n"
	"msr fpcr, x5\n"
	"ldp q8, q9, [sp, #80]\n"
	"ldp q10, q11, [sp, #112]\n"
	"ldp q12, q13, [sp, #144]\n"
	"ldp q14, q15, [sp, #176]\n"
	"ldr x24, [sp, #208]\n"
	"ldp x18, x19, [sp, #16]\n"
	"ldp x20, x21, [sp, #32]\n"
	"ldp x22, x23, [sp, #48]\n"
	"add sp, sp, #224\n"
	"ret\n"
	".size thread_regs_asm, .-thread_regs_asm\n"
);
#endif
