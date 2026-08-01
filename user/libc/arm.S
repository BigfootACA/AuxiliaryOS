#include<defines.h>
#include<asm.h>
#include<kernel/asm.h>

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
