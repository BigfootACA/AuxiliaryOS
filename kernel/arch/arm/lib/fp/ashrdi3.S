#include<asm.h>
#include<kernel/core/asm.h>

DECL_ASM_FUNC(__ashrdi3)
	cmp r2, #31
	bls 1f
	cmp r2, #63
	subls r2, r2, #32
	mov ip, r1, asr #31
	movls r2, r1, asr r2
	movhi r2, ip
	mov r0, r2
	mov r1, ip
	bx lr
1:	cmp r2, #0
	rsbne r3, r2, #32
	movne r3, r1, asl r3
	movne r1, r1, asr r2
	orrne r0, r3, r0, lsr r2
	bx lr
