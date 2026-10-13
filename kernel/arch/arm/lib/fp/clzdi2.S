#include<asm.h>
#include<kernel/core/asm.h>

DECL_ASM_FUNC(__clzdi2)
	cmp r1, #0
	clzeq r0, r0
	clzne r0, r1
	addeq r0, r0, #32
	bx lr
