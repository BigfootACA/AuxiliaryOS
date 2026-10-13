#include<asm.h>
#include<kernel/core/asm.h>

DECL_ASM_FUNC(__aeabi_uidiv)
DECL_ASM_FUNC(__aeabi_uidivmod)
	rsbs r12, r1, r0, lsr #4
	mov r2, #0
	bcc __arm_div4
	rsbs r12, r1, r0, lsr #8
	bcc __arm_div8
	mov r3, #0
	b __arm_div_large

DECL_ASM_FUNC(__aeabi_idiv)
DECL_ASM_FUNC(__aeabi_idivmod)
	orrs r12, r0, r1
	bmi __arm_div_negative
	rsbs r12, r1, r0, lsr #1
	mov r2, #0
	bcc __arm_div1
	rsbs r12, r1, r0, lsr #4
	bcc __arm_div4
	rsbs r12, r1, r0, lsr #8
	bcc __arm_div8
	mov r3, #0
	b __arm_div_large
DECL_ASM_FUNC(__arm_div8)
	rsbs r12, r1, r0, lsr #7
	subcs r0, r0, r1, lsl #7
	adc r2, r2, r2
	rsbs r12, r1, r0,lsr #6
	subcs r0, r0, r1, lsl #6
	adc r2, r2, r2
	rsbs r12, r1, r0, lsr #5
	subcs r0, r0, r1, lsl #5
	adc r2, r2, r2
	rsbs r12, r1, r0, lsr #4
	subcs r0, r0, r1, lsl #4
	adc r2, r2, r2
DECL_ASM_FUNC(__arm_div4)
	rsbs r12, r1, r0, lsr #3
	subcs r0, r0, r1, lsl #3
	adc r2, r2, r2
	rsbs r12, r1, r0, lsr #2
	subcs r0, r0, r1, lsl #2
	adcs r2, r2, r2
	rsbs r12, r1, r0, lsr #1
	subcs r0, r0, r1, lsl #1
	adc r2, r2, r2
DECL_ASM_FUNC(__arm_div1)
	subs r1, r0, r1
	movcc r1, r0
	adc r0, r2, r2
	bx r14

DECL_ASM_FUNC(__arm_div_negative)
	ands r2, r1, #0x80000000
	rsbmi r1, r1, #0
	eors r3, r2, r0, asr #32
	rsbcs r0, r0, #0
	rsbs r12, r1, r0, lsr #4
	bcc 1f
	rsbs r12, r1, r0, lsr #8
	bcc 2f

DECL_ASM_FUNC(__arm_div_large)
	lsl r1, r1, #6
	rsbs r12, r1, r0, lsr #8
	orr r2, r2, #0xfc000000
	bcc 2f
	lsl r1, r1, #6
	rsbs r12, r1, r0, lsr #8
	orr r2, r2, #0x3f00000
	bcc 2f
	lsl r1, r1, #6
	rsbs r12, r1, r0, lsr #8
	orr r2, r2, #0xfc000
	orrcs r2, r2, #0x3f00
	lslcs r1, r1, #6
	rsbs r12, r1, #0
	bcs __aeabi_idiv0
3:	lsrcs r1, r1, #6
2:	rsbs r12, r1, r0, lsr #7
	subcs r0, r0, r1, lsl #7
	adc r2, r2, r2
	rsbs r12, r1, r0, lsr #6
	subcs r0, r0, r1, lsl #6
	adc r2, r2, r2
	rsbs r12, r1, r0, lsr #5
	subcs r0, r0, r1, lsl #5
	adc r2, r2, r2
	rsbs r12, r1, r0, lsr #4
	subcs r0, r0, r1, lsl #4
	adc r2, r2, r2
1:	rsbs r12, r1, r0, lsr #3
	subcs r0, r0, r1, lsl #3
	adc r2, r2, r2
	rsbs r12, r1, r0, lsr #2
	subcs r0, r0, r1, lsl #2
	adcs r2, r2, r2
	bcs 3b
	rsbs r12, r1, r0, lsr #1
	subcs r0, r0, r1, lsl #1
	adc r2, r2, r2
	subs r1, r0, r1
	movcc r1, r0
	adc r0, r2, r2
	asrs r3, r3, #31
	rsbmi r0, r0, #0
	rsbcs r1, r1, #0
	bx r14

DECL_ASM_FUNC(__aeabi_idiv0)
	bx r14
