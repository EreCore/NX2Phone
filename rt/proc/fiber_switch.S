/* SPDX-License-Identifier: GPL-2.0-or-later
 * Save a call frame and return on the next fiber's stack.
 * Project maintainer: EreCore (Dean Schroeder)
 */
	.text
	.p2align 4
	.global nx2p_ctx_switch
	.type nx2p_ctx_switch, %function
nx2p_ctx_switch:
#if defined(__aarch64__)
	/* TPIDR_EL0 belongs to the worker. The guest saves x18 at its own boundary. */
	stp	x19, x20, [x0, #0]
	stp	x21, x22, [x0, #16]
	stp	x23, x24, [x0, #32]
	stp	x25, x26, [x0, #48]
	stp	x27, x28, [x0, #64]
	stp	x29, x30, [x0, #80]
	mov	x9, sp
	mrs	x10, fpcr
	stp	x9, x10, [x0, #96]
	stp	d8, d9, [x0, #112]
	stp	d10, d11, [x0, #128]
	stp	d12, d13, [x0, #144]
	stp	d14, d15, [x0, #160]

	ldp	d14, d15, [x1, #160]
	ldp	d12, d13, [x1, #144]
	ldp	d10, d11, [x1, #128]
	ldp	d8, d9, [x1, #112]
	ldp	x9, x10, [x1, #96]
	msr	fpcr, x10
	mov	sp, x9
	ldp	x29, x30, [x1, #80]
	ldp	x27, x28, [x1, #64]
	ldp	x25, x26, [x1, #48]
	ldp	x23, x24, [x1, #32]
	ldp	x21, x22, [x1, #16]
	ldp	x19, x20, [x1, #0]
	ret
#elif defined(__x86_64__)
	/* Same call boundary for native tests (System V AMD64). */
	movq	%rsp, 0(%rdi)
	movq	%rbx, 8(%rdi)
	movq	%rbp, 16(%rdi)
	movq	%r12, 24(%rdi)
	movq	%r13, 32(%rdi)
	movq	%r14, 40(%rdi)
	movq	%r15, 48(%rdi)
	stmxcsr	56(%rdi)
	fnstcw	60(%rdi)
	ldmxcsr	56(%rsi)
	fldcw	60(%rsi)
	movq	48(%rsi), %r15
	movq	40(%rsi), %r14
	movq	32(%rsi), %r13
	movq	24(%rsi), %r12
	movq	16(%rsi), %rbp
	movq	8(%rsi), %rbx
	movq	0(%rsi), %rsp
	ret
#else
#error unsupported fiber architecture
#endif
	.size nx2p_ctx_switch, .-nx2p_ctx_switch

	.global nx2p_host_tp
	.type nx2p_host_tp, %function
nx2p_host_tp:
#if defined(__aarch64__)
	mrs	x0, tpidr_el0
#else
	movq	%fs:0, %rax
#endif
	ret
	.size nx2p_host_tp, .-nx2p_host_tp
	.section .note.GNU-stack,"",%progbits
