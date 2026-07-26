#include<defines.h>
#include<limits.h>
#include<asm.h>
#include<kernel/asm.h>
#include<kernel/kernel.h>

.section .text,"ax",@progbits

DECL_ASM_FUNC(syscall)
	push8(x1,x2,x3,x4,x5,x6,x7,x8)
	mov x8, x0
	mov x0, x1
	mov x1, x2
	mov x2, x3
	mov x3, x4
	mov x4, x5
	mov x5, x6
	mov x6, x7
	svc #0
	pop8(x1,x2,x3,x4,x5,x6,x7,x8)
	ret
END_ASM_FUNC(syscall)
