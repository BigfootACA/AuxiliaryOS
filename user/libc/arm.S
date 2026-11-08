#include<defines.h>
#include<asm.h>
#include<kernel/core/asm.h>

.fpu vfpv4

.section .text,"ax"

/*
 * intn_t syscall(intn_t number,...)
 *
 * The C call puts number/a0/a1/a2 in r0-r3 and a3-a5 on the caller's
 * stack. The ARM EABI syscall convention instead uses r7 for the number and
 * r0-r5 for the arguments. Keep the stack 8-byte aligned across the trap.
 */
DECL_ASM_FUNC(syscall)
	push {r4, r5, r7, lr}
	mov r7, r0
	mov r0, r1
	mov r1, r2
	mov r2, r3
	ldr r3, [sp, #16]
	ldr r4, [sp, #20]
	ldr r5, [sp, #24]
	svc #0
	pop {r4, r5, r7, pc}
END_ASM_FUNC(syscall)

/* int __clone(fn, stack, flags, arg, parent_tid, tls, child_tid) */
DECL_ASM_FUNC(__clone)
	push {r4-r7}
	ldr r5, [sp, #16]
	ldr r6, [sp, #20]
	ldr r4, [sp, #24]
	bic r1, r1, #7
	sub r1, r1, #8
	str r0, [r1]
	str r3, [r1, #4]
	mov r0, r2
	mov r2, r5
	mov r3, r6
	mov r7, #120
	svc #0
	cmp r0, #0
	bne 1f
	ldr r3, [sp]
	ldr r0, [sp, #4]
	blx r3
	mov r7, #93
	svc #0
	// exit never returns; trap rather than wait for a wake that cannot come
	udf #0
1:	pop {r4-r7}
	bx lr
END_ASM_FUNC(__clone)

DECL_ASM_FUNC(__set_thread_pointer)
	mcr p15, 0, r0, c13, c0, 2
	isb
	bx lr
END_ASM_FUNC(__set_thread_pointer)

DECL_ASM_FUNC(__get_thread_pointer)
	mrc p15, 0, r0, c13, c0, 2
	bx lr
END_ASM_FUNC(__get_thread_pointer)

/* AAPCS32 non-volatile integer, stack, link and VFP state. */
DECL_ASM_FUNC(setjmp)
	stmia r0!, {r4-r11}
	str sp, [r0], #4
	str lr, [r0], #4
	vstmia r0!, {d8-d15}
	mov r0, #0
	bx lr
END_ASM_FUNC(setjmp)

DECL_ASM_FUNC(longjmp)
	cmp r1, #0
	moveq r1, #1
	ldmia r0!, {r4-r11}
	ldr r2, [r0], #4
	ldr r3, [r0], #4
	vldmia r0!, {d8-d15}
	mov sp, r2
	mov lr, r3
	mov r0, r1
	bx lr
END_ASM_FUNC(longjmp)
