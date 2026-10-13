#include<asm.h>
#include<kernel/core/asm.h>

DECL_ASM_FUNC(__umodsi3)
	stmfd sp!, {r4, r5, r7, lr}
	add r7, sp, #8
	mov r5, r0
	mov r4, r1
	bl __udivsi3
	mul r0, r4, r0
	rsb r0, r0, r5
	ldmfd sp!, {r4, r5, r7, pc}
