#include<asm.h>
#include<kernel/core/asm.h>

DECL_ASM_FUNC(__ARM_ll_mullu)
	mov r3, #0
DECL_ASM_FUNC(__aeabi_lmul)
	stmdb sp!, {lr}
	mov lr, r0
	umull r0, ip, r2, lr
	mla r1, r2, r1, ip
	mla r1, r3, lr, r1
	ldmia sp!, {pc}
