#include<asm.h>
#include<kernel/core/asm.h>

DECL_ASM_FUNC(__ctzsi2)
	rsb r1, r0, #0
	and r0, r0, r1
	clz r0, r0
	rsb r0, r0, #31
	bx lr
