#include<asm.h>
#include<kernel/core/asm.h>

DECL_ASM_FUNC(__ucmpdi2)
	stmfd sp!, {r4, r5, r8, lr}
	cmp r1, r3
	mov r8, r0
	mov r4, r2
	mov r5, r3
	bcc 1f
	bhi 2f
	cmp r0, r2
	bcc 1f
	movls r0, #1
	bls 3f
	b 2f
1:	mov r0, #0
	b 3f
2:	mov r0, #2
3:	ldmfd sp!, {r4, r5, r8, pc}
