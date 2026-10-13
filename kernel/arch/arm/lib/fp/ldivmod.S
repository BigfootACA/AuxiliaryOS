#include<asm.h>
#include<kernel/core/asm.h>

DECL_ASM_FUNC(__aeabi_ldivmod)
	push {r4, lr}
	asrs r4, r1, #1
	eor r4, r4, r3, LSR #1
	bpl 1f
	rsbs r0, r0, #0
	rsc r1, r1, #0
1:	tst r3, r3
	bpl 2f
	rsbs r2, r2, #0
	rsc r3, r3, #0
2:	bl __aeabi_uldivmod
	tst r4, #0x40000000
	beq 3f
	rsbs r0, r0, #0
	rsc r1, r1, #0
3:	tst r4, #0x80000000
	beq 4f
	rsbs r2, r2, #0
	rsc r3, r3, #0
4:	pop {r4, pc}



