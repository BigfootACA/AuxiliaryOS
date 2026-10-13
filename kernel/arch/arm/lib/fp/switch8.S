#include<asm.h>
#include<kernel/core/asm.h>

.syntax unified

DECL_ASM_FUNC(__switch8)
	ldrb ip, [lr, #-1]
	cmp r0, ip
	ldrsbcc r0, [lr, r0]
	ldrsbcs r0, [lr, ip]
	add ip, lr, r0, lsl #1
	bx ip
