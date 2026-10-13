#include<asm.h>
#include<kernel/core/asm.h>

DECL_ASM_FUNC(__aeabi_llsl)
	subs r3, r2, #0x20
	bpl 1f
	rsb r3, r2, #0x20
	lsl r1, r1, r2
	orr r1, r1, r0, lsr r3
	lsl r0, r0, r2
	bx lr
1:	lsl r1, r0, r3
	mov r0, #0
	bx lr
