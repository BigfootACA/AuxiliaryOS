#include<asm.h>
#include<kernel/core/asm.h>

DECL_ASM_FUNC(__aeabi_ulcmp)
	stmfd sp!, {r4, r5, r8}
	cmp r3, r1
	mov r8, r0
	mov r9, r1
	mov r4, r2
	mov r5, r3
	bls 3f
2:	mvn r0, #0
1:	ldmfd sp!, {r4, r5, r8}
	bx lr
3:	beq 5f
4:	cmp r9, r5
	bhi 7f
	beq 8f
	cmp r8, r4
6:	cmpeq r9, r5
	moveq r0, #0
	beq 1b
	b 1b
8:	cmp r8, r4
	bls 6b
7:	mov r0, #1
	b 1b
5:	cmp r2, r0
	bhi 2b
	b 4b
