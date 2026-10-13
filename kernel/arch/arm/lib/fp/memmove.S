#include<asm.h>
#include<kernel/core/asm.h>

DECL_ASM_FUNC(memmove)
	cmp r2, #0
	bxeq lr
	cmp r0, r1
	bxeq lr
	bhi memmove_backward
memmove_forward:
	ldrb r3, [r1], #1
	strb r3, [r0], #1
	subs r2, r2, #1
	bxeq lr
	b memmove_forward
memmove_backward:
	add r0, r2
	add r1, r2
memmove_backward_loop:
	ldrb r3, [r1, #-1]!
	strb r3, [r0, #-1]!
	subs r2, r2, #1
	bxeq lr
	b memmove_backward_loop
