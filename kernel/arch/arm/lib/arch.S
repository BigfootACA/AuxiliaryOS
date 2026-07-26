#include<asm.h>
#include<kernel/asm.h>

DECL_ASM_FUNC(cpu_relax)
	nop;nop;nop;nop;nop;nop;nop;nop;nop
	bx lr

DECL_ASM_FUNC(cpu_freeze)
	mov r0, #0xFFFFFFFF
	str r0, [r0]
	bl cpu_relax
	b cpu_freeze
