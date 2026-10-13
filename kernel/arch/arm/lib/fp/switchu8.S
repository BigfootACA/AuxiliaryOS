#include<asm.h>
#include<kernel/core/asm.h>

.syntax unified

DECL_ASM_FUNC(__switchu8)
	ldrb ip, [lr, #-1]
	cmp r0, ip
	ldrbcc r0, [lr, r0]
	ldrbcs r0, [lr, ip]
	add ip, lr, r0, lsl #1
	bx ip

