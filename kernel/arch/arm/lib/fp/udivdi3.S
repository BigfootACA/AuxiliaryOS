#include<asm.h>
#include<kernel/core/asm.h>

DECL_ASM_FUNC(__udivdi3)
	stmfd sp!, {r7, lr}
	add r7, sp, #0
	sub sp, sp, #8
	mov ip, #0
	str ip, [sp, #0]
	bl __udivmoddi4
	sub sp, r7, #0
	ldmfd sp!, {r7, pc}
