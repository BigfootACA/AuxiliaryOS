/* SPDX-License-Identifier: LGPL-3.0-or-later */
.syntax unified
.text
.globl __coro_context_switch
.type __coro_context_switch,%function
__coro_context_switch:
	stmia r0,{r4-r11}
	str sp,[r0,#32]
	str lr,[r0,#36]
#ifdef __ARM_FP
	add r2,r0,#40
	vstmia r2,{d8-d15}
	vmrs r2,fpscr
	str r2,[r0,#104]
	add r2,r1,#40
	vldmia r2,{d8-d15}
	ldr r2,[r1,#104]
	vmsr fpscr,r2
#endif
	ldmia r1,{r4-r11}
	ldr sp,[r1,#32]
	ldr lr,[r1,#36]
	bx lr
.size __coro_context_switch,.-__coro_context_switch
.globl __coro_bootstrap
.type __coro_bootstrap,%function
__coro_bootstrap:
	mov r0,r5
	blx r4
	udf #0
.size __coro_bootstrap,.-__coro_bootstrap
.section .note.GNU-stack,"",%progbits
