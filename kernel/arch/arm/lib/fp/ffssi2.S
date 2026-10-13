#include<asm.h>
#include<kernel/core/asm.h>

DECL_ASM_FUNC(__ffssi2)
	cmp r0, #0
	rsbne r3, r0, #0
	andne r0, r0, r3
	clzne r0, r0
	rsbne r0, r0, #32
	bx lr
