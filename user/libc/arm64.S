#include<defines.h>
#include<limits.h>
#include<asm.h>
#include<kernel/core/asm.h>
#include<kernel/core/kernel.h>

.section .text,"ax",@progbits

DECL_ASM_FUNC(syscall)
	push8(x1,x2,x3,x4,x5,x6,x7,x8)
	mov x8, x0
	mov x0, x1
	mov x1, x2
	mov x2, x3
	mov x3, x4
	mov x4, x5
	mov x5, x6
	mov x6, x7
	svc #0
	pop8(x1,x2,x3,x4,x5,x6,x7,x8)
	ret
END_ASM_FUNC(syscall)

/*
 * int __clone(fn, stack, flags, arg, parent_tid, tls, child_tid)
 *
 * The child resumes immediately after svc with its new stack active. Keep
 * the start function and argument on that stack so no parent-frame state is
 * consumed after clone switches SP.
 */
DECL_ASM_FUNC(__clone)
	and x1, x1, #-16
	stp x0, x3, [x1, #-16]!
	mov x0, x2
	mov x2, x4
	mov x3, x5
	mov x4, x6
	mov x8, #220
	svc #0
	cbnz x0, 1f
	ldp x1, x0, [sp]
	blr x1
	mov x8, #93
	svc #0
	// exit never returns; trap rather than wait for a wake that cannot come
	brk #0
1:	ret
END_ASM_FUNC(__clone)

DECL_ASM_FUNC(__set_thread_pointer)
	msr tpidr_el0, x0
	isb
	ret
END_ASM_FUNC(__set_thread_pointer)

DECL_ASM_FUNC(__get_thread_pointer)
	mrs x0, tpidr_el0
	ret
END_ASM_FUNC(__get_thread_pointer)

/* AAPCS64 non-volatile integer, stack, link and SIMD state. */
DECL_ASM_FUNC(setjmp)
	stp x19, x20, [x0, #0]
	stp x21, x22, [x0, #16]
	stp x23, x24, [x0, #32]
	stp x25, x26, [x0, #48]
	stp x27, x28, [x0, #64]
	stp x29, x30, [x0, #80]
	mov x2, sp
	str x2, [x0, #96]
	stp d8, d9, [x0, #104]
	stp d10, d11, [x0, #120]
	stp d12, d13, [x0, #136]
	stp d14, d15, [x0, #152]
	mov w0, wzr
	ret
END_ASM_FUNC(setjmp)

DECL_ASM_FUNC(longjmp)
	cbnz w1, 1f
	mov w1, #1
1:
	ldp x19, x20, [x0, #0]
	ldp x21, x22, [x0, #16]
	ldp x23, x24, [x0, #32]
	ldp x25, x26, [x0, #48]
	ldp x27, x28, [x0, #64]
	ldp x29, x30, [x0, #80]
	ldr x2, [x0, #96]
	ldp d8, d9, [x0, #104]
	ldp d10, d11, [x0, #120]
	ldp d12, d13, [x0, #136]
	ldp d14, d15, [x0, #152]
	mov sp, x2
	mov w0, w1
	ret
END_ASM_FUNC(longjmp)
